#include "NetworkTestPCH.h"

#include <Foundation/IO/FileSystem/FileReader.h>
#include <Foundation/IO/FileSystem/FileWriter.h>
#include <Foundation/IO/OSFile.h>
#include <Foundation/Profiling/FrameMetrics.h>
#include <Foundation/Profiling/Profiling.h>
#include <Foundation/Types/Uuid.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <GameEngine/PlatformServices/Backends/MockPlatformBackend.h>
#include <GameEngine/PlatformServices/PlatformServices.h>
#include <NetworkPlugin/Core/NetworkCommandLine.h>
#include <NetworkPlugin/Core/NetworkProfileAnalysis.h>
#include <NetworkPlugin/Core/NetworkProfiler.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

namespace
{
  plDynamicArray<plUInt8> MakeMessage(plUInt8 uiMessageID, std::initializer_list<plUInt32> values, plUInt32 uiPayload = 0)
  {
    plDynamicArray<plUInt8> message;
    message.PushBack(uiMessageID);
    for (plUInt32 uiValue : values)
    {
      const plUInt8* pBytes = reinterpret_cast<const plUInt8*>(&uiValue);
      message.PushBackRange(plArrayPtr<const plUInt8>(pBytes, 4));
    }
    for (plUInt32 i = 0; i < uiPayload; ++i)
      message.PushBack(static_cast<plUInt8>(i));
    return message;
  }

  plNetworkProfileSample MakeSample(double fTime, plUInt16 uiEntry, plUInt32 uiBytes, bool bReceived = false)
  {
    plNetworkProfileSample sample;
    sample.m_fTime = fTime;

    plNetworkProfileConnectionSample& connection = sample.m_Connections.ExpandAndGetRef();
    connection.m_uiConnection = 7;
    (bReceived ? connection.m_uiBytesReceived : connection.m_uiBytesSent) = uiBytes;
    (bReceived ? connection.m_uiWireBytesReceived : connection.m_uiWireBytesSent) = uiBytes + 28;
    (bReceived ? connection.m_uiMessagesReceived : connection.m_uiMessagesSent) = 1;
    connection.m_fRttMs = 20.0f;

    plNetworkProfileEntrySample& entry = sample.m_Entries.ExpandAndGetRef();
    entry.m_uiEntry = uiEntry;
    entry.m_bReceived = bReceived;
    entry.m_uiBytes = uiBytes;
    entry.m_uiMessages = 1;
    return sample;
  }
} // namespace

PL_CREATE_SIMPLE_TEST(Network, PlatformTraffic)
{
  // The mock echoes only the local user. A second user receives a different payload without echoing it.
  plPlatformServices hub;
  plMockPlatformBackend transport;
  if (!PL_TEST_BOOL(transport.Initialize(hub).Succeeded()))
    return;
  PL_SCOPE_EXIT(transport.Shutdown());
  transport.SetLatency(plTime::MakeZero());
  auto friends = transport.QueryFriends();
  transport.Tick();
  if (!PL_TEST_BOOL(friends->Succeeded() && !friends->GetResult().m_Users.IsEmpty()))
    return;

  plNetworkConfig config;
  config.m_sServerAddress = "127.0.0.1";
  config.m_bLoopbackOnly = true;
  auto* pPeer = plNetworkPeer::CreatePeer(config);
  if (!PL_TEST_BOOL(pPeer != nullptr))
    return;
  PL_SCOPE_EXIT(plNetworkPeer::DestroyPeer(pPeer));
  plDriverPlatform driver;
  if (!PL_TEST_BOOL(plNetworkTestAccess::Platform(driver, &transport, pPeer, 2).Succeeded()))
    return;

  const auto remote = friends->GetResult().m_Users[0].m_Id;
  plNetworkEvent event;
  if (!PL_TEST_BOOL(transport.Connect(transport.GetLocalUser().m_Id).Succeeded() && driver.PopEvent(event).Succeeded()))
    return;
  const auto first = event.m_Sender;
  if (!PL_TEST_BOOL(transport.Connect(remote).Succeeded() && driver.PopEvent(event).Succeeded()))
    return;
  const auto second = event.m_Sender;
  PL_TEST_BOOL(first.m_uiConnectionID != second.m_uiConnectionID);

  plUInt8 data[5] = {};
  const auto channel = plNetworkChannelTypeEnum::ReliableOrdered;
  driver.SendMessages(channel, plNetworkMessage(data, 0, 5, 3, 0), first);
  driver.SendMessages(channel, plNetworkMessage(data, 0, 5, 5, 0), second);
  plDynamicArray<plNetworkConnection> both;
  both.PushBack(first);
  both.PushBack(second);
  driver.SendMessages(channel, plNetworkMessage(data, 0, 5, 2, 0), both);
  for (plUInt32 i = 0; i < 2; ++i)
  {
    if (!PL_TEST_BOOL(driver.PopEvent(event).Succeeded() && event.m_EventType == plNetworkEventTypeEnum::Message))
      return;
    PL_TEST_INT(event.m_Sender.m_uiConnectionID, first.m_uiConnectionID);
    pPeer->DestroyMessage(event.m_Message);
  }

  PL_TEST_INT(driver.GetStats(first).m_uiTotalBytesSent, 5);
  PL_TEST_INT(driver.GetStats(second).m_uiTotalBytesSent, 7);
  PL_TEST_INT(driver.GetStats(first).m_uiTotalBytesReceived, 5);
  PL_TEST_INT(driver.GetStats(second).m_uiTotalBytesReceived, 0);
  PL_TEST_INT(driver.GetStats(second).m_uiTotalPacketsSent, 2);
  PL_TEST_INT(driver.GetStats().m_uiTotalPacketsSent, 4);
  PL_TEST_INT(driver.GetStats().m_uiTotalBytesSent, 12);
  PL_TEST_INT(driver.GetStats().m_uiTotalBytesReceived, 5);

  transport.Disconnect(remote);
  // The provider is already disconnected but the driver has not consumed the notification yet.
  driver.SendMessages(channel, plNetworkMessage(data, 0, 5, 3, 0), second);
  PL_TEST_INT(driver.GetStats(second).m_uiTotalBytesSent, 7);
  PL_TEST_BOOL(driver.PopEvent(event).Succeeded() && event.m_EventType == plNetworkEventTypeEnum::Disconnected);
  PL_TEST_INT(driver.GetStats(second).m_uiTotalBytesSent, 0);
  PL_TEST_INT(driver.GetStats(first).m_uiTotalBytesSent, 5);
  PL_TEST_INT(driver.GetStats().m_uiTotalBytesSent, 12);
}

PL_CREATE_SIMPLE_TEST(Network, TrafficTab)
{
  const bool bEntries = plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Entries", false);
  const bool bPrevious = plNetworkProfiler::IsEnabled();
  if (bEntries)
  {
    plNetworkProfiler::SetEnabled(true);
  }
  PL_SCOPE_EXIT(
    if (bEntries)
    {
      plNetworkProfiler::SetEnabled(bPrevious);
    });

  // The two worlds use the real ENet driver on an ephemeral loopback port.
  AdmissionObserver observer;
  NetworkEndpoint host;
  NetworkEndpoint client;
  observer.m_pModule = host.m_pModule;
  host.m_pModule->RegisterNetworkObject(&observer);
  if (!PL_TEST_BOOL(host.StartAs(NetworkEndpoint::Role::Server, 0, true)))
  {
    return;
  }

  const auto* pHost = plNetworkTestAccess::Host(host.m_pModule->GetPeer());
  // ENet stores IPv4 addresses as IPv6-mapped values on this platform.
  ENetAddress loopback = {};
  if (!PL_TEST_BOOL(enet_address_set_host(&loopback, "127.0.0.1") == 0) ||
      !PL_TEST_BOOL(pHost && plMemoryUtils::Compare(&pHost->address.host, &loopback.host, 1) == 0))
  {
    return;
  }

  if (!PL_TEST_BOOL(client.Start(false, pHost->address.port)) ||
      !PL_TEST_BOOL(PumpUntil(host, &client, nullptr, [&]
        { return client.m_pModule->IsConnected(); })))
  {
    return;
  }

  plStringBuilder path = plTestFramework::GetInstance()->GetAbsOutputPath();
  plStringBuilder fileName;
  fileName.SetFormat("TrafficTab-{0}.plprof", pHost->address.port);
  path.AppendPath(fileName);
  if (!PL_TEST_BOOL(!plOSFile::ExistsFile(path)))
  {
    return;
  }

  plProfilingSystem::SessionDesc desc;
  desc.m_sAppName = "Traffic loopback";
  const auto port = plCommandLineUtils::GetGlobalInstance()->GetIntOption("-TrafficTabPort", 0);
  if (!PL_TEST_BOOL(port == 0 || (port >= 24000 && port < 44000)))
  {
    return;
  }
  desc.m_uiListenPort = static_cast<plUInt16>(port);
  desc.m_sCaptureFile = path;
  if (!PL_TEST_BOOL(plProfilingSystem::StartSession(desc).Succeeded()))
  {
    return;
  }
  PL_SCOPE_EXIT(plProfilingSystem::StopSession());

  // In the live test only world updates may register the group before traffic.
  // A broken automatic binding must cause the external totals check to fail.
  if (bEntries || plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Traffic", false))
  {
    host.Pump();
    client.Pump();
  }
  else if (!PL_TEST_BOOL(plNetworkProfiler::RegisterTrafficTab() != 0))
  {
    return;
  }

  const plUInt32 uiMessages = port ? 960 : 32;
  const bool bFindings = bEntries && plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Findings", false);
  plNetworkFindingPublisher publisher;
  for (plUInt32 i = 0; i < uiMessages; ++i)
  {
    {
      PL_LOCK(client.m_World.GetWriteMarker());
      auto* pPeer = client.m_pModule->GetPeer();
      if (!PL_TEST_BOOL(pPeer != nullptr))
      {
        return;
      }

      auto message = pPeer->BeginSendMessage();
      message.WriteUInt8(plNetworkMessageIDs::UserMessageStart);
      message.WriteUInt32(i);
      message.SetChannelType(plNetworkChannelTypeEnum::ReliableOrdered);
      PL_TEST_BOOL(pPeer->SendToServer(message).Succeeded());
    }

    client.Pump();
    host.Pump();
    if (bFindings && i % 10 == 9)
    {
      // This fixture has a bounded 960-message session. Production callers should
      // reuse completed analyses, never rebuild a long history under the recorder lock.
      plNetworkProfileAnalysis analysis;
      plNetworkProfiler::ReadCapture(client.m_pModule->GetPeer(), [&](const plNetworkProfileCapture& capture)
        { analysis.Analyze(capture); });
      PL_TEST_BOOL(publisher.Publish(analysis));
    }
    if (port)
    {
      plThreadUtils::Sleep(plTime::MakeFromMilliseconds(20));
    }
    plProfilingSystem::StartNewFrame();
  }

  publisher.Reset();
  PL_TEST_BOOL(plProfilingSystem::IsActive());
  const auto receivedAll = [&]()
  {
    plProfilingSystem::StartNewFrame();
    return observer.m_uiMessages == uiMessages;
  };
  PL_TEST_BOOL(PumpUntil(host, &client, nullptr, receivedAll));
  PL_TEST_INT(observer.m_uiMessages, uiMessages);
  if (!bEntries)
  {
    const auto handle = plNetworkProfiler::RegisterTrafficTab();
    PL_TEST_BOOL(handle != 0);
    PL_TEST_INT(plFrameMetrics::LostWindows(handle), 0);
  }
  PL_TEST_INT(plFrameMetrics::LiveDrops(), 0);
}

PL_CREATE_SIMPLE_TEST(Network, Profiler)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "A retired ENet connection stops contributing to the profiler")
  {
    NetworkEndpoint host, first, second;
    if (!PL_TEST_BOOL(host.StartAs(NetworkEndpoint::Role::Server, 0, true)) ||
        !PL_TEST_BOOL(first.StartAs(NetworkEndpoint::Role::Client, host.GetPort(), true)) ||
        !PL_TEST_BOOL(PumpUntil(host, &first, nullptr, [&] { return first.m_pModule->IsConnected(); })) ||
        !PL_TEST_BOOL(second.StartAs(NetworkEndpoint::Role::Client, host.GetPort(), true)) ||
        !PL_TEST_BOOL(PumpUntil(host, &first, &second, [&] { return second.m_pModule->IsConnected(); })))
      return;

    if (!PL_TEST_BOOL(host.FindClient(first) != nullptr && host.FindClient(second) != nullptr))
      return;
    const auto active = host.FindClient(first)->m_Connection;
    const auto retired = host.FindClient(second)->m_Connection;
    auto* pDriver = host.m_pModule->GetPeer()->GetDriver();
    PL_TEST_BOOL(pDriver->GetStats(retired).m_uiTotalBytesSent > 0);
    second.Stop();
    PL_TEST_BOOL(PumpUntil(host, &first, nullptr, [&] { return host.m_pModule->GetClients().GetCount() == 1; }));
    PL_TEST_BOOL(pDriver->GetStats(active).m_uiTotalBytesSent > 0);
    PL_TEST_INT(pDriver->GetStats(retired).m_uiTotalBytesSent, 0);
    PL_TEST_INT(pDriver->GetStats(retired).m_uiTotalBytesReceived, 0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Messages are attributed from their header")
  {
    plNetworkProfileCapture::EntryId id;

    auto replicate = MakeMessage(plNetworkMessageIDs::ObjectReplicate, {3, 42}, 10);
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(replicate, id), plNetworkTrafficCategory::Replication);
    PL_TEST_INT(id.m_uiNetID, 42);
    PL_TEST_INT(id.m_uiRpcID, 0);

    auto rpc = MakeMessage(plNetworkMessageIDs::ObjectRpc, {0xBEEF, 9});
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(rpc, id), plNetworkTrafficCategory::Rpc);
    PL_TEST_INT(id.m_uiRpcID, 0xBEEF);
    PL_TEST_INT(id.m_uiNetID, 9);

    auto transform = MakeMessage(plNetworkMessageIDs::TransformState, {17}, 30);
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(transform, id), plNetworkTrafficCategory::Transform);
    PL_TEST_INT(id.m_uiNetID, 17);

    auto spawn = MakeMessage(plNetworkMessageIDs::ObjectSpawn, {5, 1});
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(spawn, id), plNetworkTrafficCategory::Spawn);
    PL_TEST_INT(id.m_uiNetID, 5);

    auto handshake = MakeMessage(plNetworkMessageIDs::Handshake, {1, 2});
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(handshake, id), plNetworkTrafficCategory::Protocol);
    PL_TEST_INT(id.m_uiNetID, 0);

    auto game = MakeMessage(130, {});
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(game, id), plNetworkTrafficCategory::Game);
    PL_TEST_STRING(plNetworkProfiler::GetMessageName(130), "Message 130");

    // a header cut short attributes to no object rather than reading past the end
    plUInt8 shortRpc[] = {plNetworkMessageIDs::ObjectRpc, 1, 2};
    PL_TEST_INT(plNetworkProfiler::ClassifyMessage(plArrayPtr<const plUInt8>(shortRpc), id), plNetworkTrafficCategory::Rpc);
    PL_TEST_INT(id.m_uiNetID, 0);

    PL_TEST_INT(plNetworkProfiler::ClassifyMessage({}, id), plNetworkTrafficCategory::Other);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Entries, top senders and bytes per second")
  {
    plNetworkProfileCapture capture;

    plNetworkProfileCapture::EntryId a{plNetworkMessageIDs::ObjectReplicate, 1, 0};
    plNetworkProfileCapture::EntryId b{plNetworkMessageIDs::ObjectRpc, 1, 77};
    const plUInt16 uiA = capture.GetOrAddEntry(a, plNetworkTrafficCategory::Replication);
    const plUInt16 uiB = capture.GetOrAddEntry(b, plNetworkTrafficCategory::Rpc);
    PL_TEST_INT(uiA, 0);
    PL_TEST_INT(uiB, 1);
    PL_TEST_INT(capture.GetOrAddEntry(a, plNetworkTrafficCategory::Replication), uiA);
    PL_TEST_INT(capture.GetEntryId(uiB).m_uiRpcID, 77);

    // A sends 100 bytes every tenth of a second, B 1000 once
    for (plUInt32 i = 0; i < 30; ++i)
      capture.AddSample(MakeSample(i * 0.1, uiA, 100));
    capture.AddSample(MakeSample(3.05, uiB, 1000));
    capture.AddSample(MakeSample(3.5, uiA, 100, true));

    plHybridArray<plNetworkProfileCapture::Total, 4> top;
    capture.GetTopEntries(0.0, false, 4, top);
    PL_TEST_INT(top.GetCount(), 2);
    PL_TEST_INT(top[0].m_uiEntry, uiA);
    PL_TEST_INT(top[0].m_uiBytes, 3000);
    PL_TEST_INT(top[0].m_uiMessages, 30);
    PL_TEST_INT(top[1].m_uiEntry, uiB);

    // the last half second only: B, and A's received bytes do not count as sent
    capture.GetTopEntries(0.5, false, 4, top);
    PL_TEST_INT(top.GetCount(), 1);
    PL_TEST_INT(top[0].m_uiEntry, uiB);

    capture.GetTopEntries(0.0, true, 4, top);
    PL_TEST_INT(top.GetCount(), 1);
    PL_TEST_INT(top[0].m_uiBytes, 100);

    // whole seconds 0, 1 and 2; second 3 is still running
    plHybridArray<plUInt32, 8> sent, received;
    capture.GetBytesPerSecond(sent, received);
    PL_TEST_INT(sent.GetCount(), 3);
    PL_TEST_INT(sent[0], 1000);
    PL_TEST_INT(sent[2], 1000);
    PL_TEST_INT(received[1], 0);

    const plNetworkProfileCapture::Totals totals = capture.GetTotals();
    PL_TEST_INT(totals.m_uiBytesSent, 4000);
    PL_TEST_INT(totals.m_uiBytesReceived, 100);
    PL_TEST_INT(totals.m_uiWireBytesSent, 4000 + 31 * 28);
    PL_TEST_FLOAT(totals.m_fAverageRttMs, 20.0f, 0.001f);

    // samples older than the window go
    capture.m_Window = plTime::MakeFromSeconds(1);
    capture.AddSample(MakeSample(4.0, uiA, 1));
    PL_TEST_BOOL(capture.m_Samples.PeekFront().m_fTime >= 3.0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A capture survives its file")
  {
    plNetworkProfileCapture capture;
    capture.m_sRole = "server";
    capture.m_sInstance = "Server \"main\"";

    const plUInt16 uiEntry = capture.GetOrAddEntry({plNetworkMessageIDs::TransformState, 5, 0}, plNetworkTrafficCategory::Transform);
    capture.m_Entries[uiEntry].m_sName = "plNetworkedTransformComponent";
    capture.m_Entries[uiEntry].m_sObject = "Player";
    for (plUInt32 i = 0; i < 20; ++i)
      capture.AddSample(MakeSample(i * 0.25, uiEntry, 64));

    const plString sFolder = plOSFile::GetTempDataFolder("plNetworkProfilerTest");
    plStringBuilder sFile(sFolder, "/capture.plNetCapture");
    PL_TEST_BOOL(capture.SaveFiles(sFile).Succeeded());

    plNetworkProfileCapture loaded;
    if (!PL_TEST_BOOL(plNetworkProfileCapture::LoadFile(sFile, loaded).Succeeded()) || !PL_TEST_INT(loaded.m_Entries.GetCount(), 1))
      return;

    PL_TEST_STRING(loaded.m_sRole, "server");
    PL_TEST_STRING(loaded.m_sInstance, "Server \"main\"");
    PL_TEST_STRING(loaded.m_Entries[0].m_sName, "plNetworkedTransformComponent");
    PL_TEST_STRING(loaded.m_Entries[0].m_sObject, "Player");
    PL_TEST_INT(loaded.m_Samples.GetCount(), 20);
    PL_TEST_INT(loaded.GetTotals().m_uiBytesSent, capture.GetTotals().m_uiBytesSent);
    PL_TEST_FLOAT(loaded.GetDuration(), capture.GetDuration(), 0.0001);

    // the summary next to it, with the quote in the instance name escaped
    plStringBuilder sJsonFile = sFile;
    sJsonFile.ChangeFileExtension("json");
    plStringBuilder sJson;
    {
      plOSFile json;
      PL_TEST_BOOL(json.Open(sJsonFile, plFileOpenMode::Read).Succeeded());
      plDynamicArray<plUInt8> content;
      json.ReadAll(content);
      content.PushBack(0);
      sJson = reinterpret_cast<const char*>(content.GetData());
    }
    PL_TEST_BOOL(sJson.FindSubString("\"instance\":\"Server \\\"main\\\"\"") != nullptr);
    PL_TEST_BOOL(sJson.FindSubString("\"bytesSent\":1280") != nullptr);
    PL_TEST_BOOL(sJson.FindSubString("\"name\":\"plNetworkedTransformComponent\"") != nullptr);

    // a file that is not a capture is refused
    plStringBuilder sBad(sFolder, "/bad.plNetCapture");
    {
      plOSFile bad;
      PL_TEST_BOOL(bad.Open(sBad, plFileOpenMode::Write).Succeeded());
      bad.Write("not a capture", 13).IgnoreResult();
    }
    PL_TEST_BOOL(plNetworkProfileCapture::LoadFile(sBad, loaded).Failed());

    plOSFile::DeleteFolder(sFolder).IgnoreResult();
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A live session is recorded on both ends")
  {
    plNetworkProfiler::SetEnabled(true);
    PL_SCOPE_EXIT(plNetworkProfiler::SetEnabled(false));

    NetworkEndpoint host;
    NetworkEndpoint client;
    PL_TEST_BOOL(host.StartAs(NetworkEndpoint::Role::Server, 27953));
    PL_TEST_BOOL(client.StartAs(NetworkEndpoint::Role::Client, 27953));

    const plTime deadline = plTime::Now() + plTime::MakeFromSeconds(10);
    while (!client.m_pModule->IsConnected() && plTime::Now() < deadline)
    {
      host.Pump();
      client.Pump();
      plThreadUtils::Sleep(plTime::MakeFromMilliseconds(5));
    }
    PL_TEST_BOOL(client.m_pModule->IsConnected());

    // a little more than a second, so time sync and a whole second of rates are in
    const plTime until = plTime::Now() + plTime::MakeFromMilliseconds(1300);
    while (plTime::Now() < until)
    {
      host.Pump();
      client.Pump();
      plThreadUtils::Sleep(plTime::MakeFromMilliseconds(5));
    }

    bool bHostRecorded = false;
    plNetworkProfiler::ReadCapture(host.m_pModule->GetPeer(), [&](const plNetworkProfileCapture& capture)
      {
        bHostRecorded = true;
        const plNetworkProfileCapture::Totals totals = capture.GetTotals();
        PL_TEST_BOOL(totals.m_uiBytesSent > 0);
        PL_TEST_BOOL(totals.m_uiBytesReceived > 0);

        // the transport sends more than the messages: its headers and acknowledgements
        PL_TEST_BOOL(totals.m_uiWireBytesSent >= totals.m_uiBytesSent);

        bool bReply = false;
        for (const plNetworkProfileEntry& entry : capture.m_Entries)
          bReply |= entry.m_sName == "HandshakeReply" && entry.m_Category == plNetworkTrafficCategory::Protocol;
        PL_TEST_BOOL(bReply);
      });
    PL_TEST_BOOL(bHostRecorded);

    bool bClientRecorded = false;
    plNetworkProfiler::ReadCapture(client.m_pModule->GetPeer(), [&](const plNetworkProfileCapture& capture)
      {
        bClientRecorded = true;
        PL_TEST_STRING(capture.m_sRole, "client");

        bool bTimeSync = false;
        for (const plNetworkProfileEntry& entry : capture.m_Entries)
          bTimeSync |= entry.m_Category == plNetworkTrafficCategory::Time;
        PL_TEST_BOOL(bTimeSync);

        // the client's one connection is its server
        PL_TEST_BOOL(!capture.m_Samples.IsEmpty());
        bool bServerConnection = false;
        for (const plNetworkProfileSample& sample : capture.m_Samples)
        {
          for (const plNetworkProfileConnectionSample& connection : sample.m_Connections)
            bServerConnection |= connection.m_uiConnection == plNetworkProfileConnectionSample::ServerConnection;
        }
        PL_TEST_BOOL(bServerConnection);
      });
    PL_TEST_BOOL(bClientRecorded);

    plStringBuilder sLive;
    plNetworkProfiler::GetLiveSummaryJson(host.m_pModule->GetPeer(), sLive);
    PL_TEST_BOOL(sLive.StartsWith("{\"sentBps\":["));
    PL_TEST_BOOL(sLive.FindSubString("\"topSent\":[") != nullptr);

    {
      PL_LOCK(client.m_World.GetWriteMarker());
      client.m_pModule->Stop();
    }
    {
      PL_LOCK(host.m_World.GetWriteMarker());
      host.m_pModule->Stop();
    }
  }
}

namespace
{
  /// Ten seconds at 60 ticks a second: three crates and a player replicate, the player fires every tick, and the
  /// server's heartbeat comes in. The budget holds updates back in second 3, connection 1's round trip spikes at 5.0 s,
  /// connection 2 loses a packet every tick of second 7, and the transport's headers are twice the messages.
  void MakeAnalysisCapture(plNetworkProfileCapture& out_capture)
  {
    struct Entry
    {
      plUInt8 m_uiMessageID;
      plUInt32 m_uiNetID;
      plUInt32 m_uiRpcID;
      plNetworkTrafficCategory::Enum m_Category;
      const char* m_szName;
      const char* m_szObject;
      plUInt32 m_uiBytes;
      bool m_bReceived;
    };

    const Entry entries[] = {
      {plNetworkMessageIDs::ObjectReplicate, 1, 0, plNetworkTrafficCategory::Transform, "plNetworkedTransform", "Crate_1", 100, false},
      {plNetworkMessageIDs::ObjectReplicate, 2, 0, plNetworkTrafficCategory::Transform, "plNetworkedTransform", "Crate_2", 20, false},
      {plNetworkMessageIDs::ObjectReplicate, 3, 0, plNetworkTrafficCategory::Transform, "plNetworkedTransform", "Crate_3", 20, false},
      {plNetworkMessageIDs::ObjectReplicate, 4, 0, plNetworkTrafficCategory::Replication, "plHealthComponent", "Player", 10, false},
      {plNetworkMessageIDs::ObjectRpc, 4, 9, plNetworkTrafficCategory::Rpc, "plWeaponComponent.Fire", "Player", 8, false},
      {plNetworkMessageIDs::Disconnect, 0, 0, plNetworkTrafficCategory::Protocol, "Disconnect", "", 4, true},
    };

    out_capture.Clear();
    for (const Entry& entry : entries)
    {
      const plUInt16 uiEntry = out_capture.GetOrAddEntry({entry.m_uiMessageID, entry.m_uiNetID, entry.m_uiRpcID}, entry.m_Category);
      out_capture.m_Entries[uiEntry].m_sName = entry.m_szName;
      out_capture.m_Entries[uiEntry].m_sObject = entry.m_szObject;
      out_capture.m_Entries[uiEntry].m_bResolved = true;
    }

    for (plUInt32 uiTick = 0; uiTick < 600; ++uiTick)
    {
      const double fTime = uiTick / 60.0;
      plNetworkProfileSample sample;
      sample.m_fTime = fTime;
      sample.m_uiBudgetSkips = (fTime >= 3.0 && fTime < 4.0) ? 3 : 0;

      plUInt32 uiSent = 0, uiReceived = 0;
      for (plUInt16 i = 0; i < PL_ARRAY_SIZE(entries); ++i)
      {
        plNetworkProfileEntrySample& entrySample = sample.m_Entries.ExpandAndGetRef();
        entrySample.m_uiEntry = i;
        entrySample.m_bReceived = entries[i].m_bReceived;
        entrySample.m_uiBytes = entries[i].m_uiBytes;
        entrySample.m_uiMessages = 1;
        (entries[i].m_bReceived ? uiReceived : uiSent) += entries[i].m_uiBytes;
      }

      plNetworkProfileConnectionSample& first = sample.m_Connections.ExpandAndGetRef();
      first.m_uiConnection = 1;
      first.m_uiBytesSent = uiSent;
      first.m_uiBytesReceived = uiReceived;
      first.m_uiWireBytesSent = uiSent * 3;
      first.m_uiWireBytesReceived = uiReceived * 3;
      first.m_uiMessagesSent = 5;
      first.m_uiMessagesReceived = 1;
      first.m_fRttMs = (fTime >= 5.0 && fTime < 5.5) ? 400.0f : 30.0f;

      plNetworkProfileConnectionSample& second = sample.m_Connections.ExpandAndGetRef();
      second.m_uiConnection = 2;
      second.m_uiMessagesSent = 1;
      second.m_fRttMs = 40.0f;
      second.m_uiPacketsLost = (fTime >= 7.0 && fTime < 8.0) ? 1 : 0;

      out_capture.AddSample(std::move(sample));
    }
  }

  const plNetworkProfileAnalysis::Finding* FindFinding(const plNetworkProfileAnalysis& analysis, plStringView sTitleStart)
  {
    for (const plNetworkProfileAnalysis::Finding& finding : analysis.m_Findings)
    {
      if (finding.m_sTitle.StartsWith(sTitleStart))
        return &finding;
    }
    return nullptr;
  }
} // namespace

PL_CREATE_SIMPLE_TEST(Network, FindingEvidence)
{
  plStringBuilder path = plTestFramework::GetInstance()->GetAbsOutputPath();
  plStringBuilder fileName;
  fileName.SetFormat("FindingEvidence-{}.plprof", plUuid::MakeUuid());
  path.AppendPath(fileName);
  if (!PL_TEST_BOOL(!plOSFile::ExistsFile(path)))
  {
    return;
  }

  plNetworkProfileCapture capture;
  MakeAnalysisCapture(capture);
  plNetworkProfileAnalysis analysis;
  analysis.Analyze(capture);
  if (!PL_TEST_BOOL(!analysis.m_Objects.IsEmpty() && analysis.m_Findings.GetCount() >= 7))
  {
    return;
  }

  plProfilingSystem::SessionDesc desc;
  desc.m_sAppName = "Finding evidence";
  desc.m_uiListenPort = 0;
  desc.m_sCaptureFile = path;
  if (!PL_TEST_BOOL(plProfilingSystem::StartSession(desc).Succeeded()))
  {
    return;
  }
  PL_SCOPE_EXIT(plProfilingSystem::StopSession());
  PL_TEST_BOOL(analysis.PublishFindings());
  plProfilingSystem::StartNewFrame();

  // A rank change must not change the linked subject in the recorded matrices.
  plMath::Swap(analysis.m_Findings[0], analysis.m_Findings[1]);
  PL_TEST_BOOL(analysis.PublishFindings());
  plProfilingSystem::StartNewFrame();

  // Ambiguous keys must lose their links without invalidating other tables.
  const auto duplicate = analysis.m_Objects[0];
  analysis.m_Objects.PushBack(duplicate);
  PL_TEST_BOOL(analysis.PublishFindings());
  plProfilingSystem::StartNewFrame();

  // A partial window followed by an empty window must clear all prior rates.
  if (plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Windows", false))
  {
    analysis.Analyze(capture, 2.25, 4.75);
    PL_TEST_BOOL(analysis.PublishWindow());
    plProfilingSystem::StartNewFrame();
    analysis.Analyze(capture, 20.0, 30.0);
    PL_TEST_BOOL(analysis.PublishWindow());
    plProfilingSystem::StartNewFrame();
  }

  // Listener ownership is independent of the selected time range.
  if (plCommandLineUtils::GetGlobalInstance()->GetIntOption("-Profiler.FindingsPort", 0) != 0)
  {
    plProfilingSystem::StopSession();
    plNetworkFindingPublisher publisher;
    PL_TEST_BOOL(publisher.Publish(analysis));
    PL_TEST_BOOL(plProfilingSystem::GetListenPort() != 0);
    plProfilingSystem::StartNewFrame();
    publisher.Reset();
    PL_TEST_BOOL(!plProfilingSystem::IsActive());
  }
}

PL_CREATE_SIMPLE_TEST(Network, ProfileAnalysis)
{
  using Analysis = plNetworkProfileAnalysis;

  plNetworkProfileCapture capture;
  MakeAnalysisCapture(capture);

  PL_TEST_BLOCK(plTestBlock::Enabled, "Names and times")
  {
    PL_TEST_STRING(Analysis::GetConnectionName(plNetworkProfileConnectionSample::ServerConnection), "Server");
    PL_TEST_STRING(Analysis::GetConnectionName(3), "Connection 3");
    PL_TEST_STRING(Analysis::FormatTime(75.4), "1:15");
    PL_TEST_STRING(Analysis::FormatTime(5.0), "0:05");
    PL_TEST_STRING(Analysis::FormatRate(2048.0), "2.0 kB/s");
    PL_TEST_STRING(Analysis::FormatSize(48.0), "48 B");
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The whole capture")
  {
    Analysis analysis;
    analysis.Analyze(capture);

    // whole seconds 0 to 8; second 9 is still running
    PL_TEST_INT(analysis.m_Seconds.GetCount(), 9);
    PL_TEST_INT(analysis.m_Seconds[2].m_Sent[plNetworkTrafficCategory::Transform], 140 * 60);
    PL_TEST_INT(analysis.m_Seconds[2].m_Received[plNetworkTrafficCategory::Protocol], 4 * 60);
    PL_TEST_INT(analysis.m_Seconds[3].m_uiBudgetSkips, 180);
    PL_TEST_INT(analysis.m_Seconds[7].m_uiPacketsLost, 60);
    PL_TEST_FLOAT(analysis.m_Seconds[5].m_fMaxRttMs, 400.0f, 0.001f);

    // 158 bytes sent and 4 received per tick, 60 ticks a second
    const Analysis::Summary& summary = analysis.m_Summary;
    PL_TEST_DOUBLE(summary.m_fDuration, 10.0, 0.001);
    PL_TEST_DOUBLE(summary.m_fSentPerSecond, 158.0 * 60.0, 0.5);
    PL_TEST_DOUBLE(summary.m_fReceivedPerSecond, 4.0 * 60.0, 0.5);
    PL_TEST_DOUBLE(summary.m_fMessagesPerSecond, 6.0 * 60.0, 0.5);
    PL_TEST_DOUBLE(summary.m_fAverageMessageSize, 162.0 / 6.0, 0.01);
    PL_TEST_DOUBLE(summary.m_fOverheadShare, 2.0 / 3.0, 0.001);
    PL_TEST_INT(summary.m_uiBudgetSkips, 180);
    PL_TEST_INT(summary.m_uiPacketsLost, 60);
    PL_TEST_FLOAT(summary.m_fMaxRttMs, 400.0f, 0.001f);

    // tables, largest share first
    PL_TEST_INT(analysis.m_Objects.GetCount(), 5);
    PL_TEST_STRING(analysis.m_Objects[0].m_sObject, "Crate_1");
    PL_TEST_DOUBLE(analysis.m_Objects[0].m_fShare, 100.0 / 162.0, 0.001);
    PL_TEST_DOUBLE(analysis.m_Objects[0].m_fMessagesPerSecond, 60.0, 0.01);
    PL_TEST_DOUBLE(analysis.m_Objects[0].m_fAverageSize, 100.0, 0.01);

    PL_TEST_INT(analysis.m_Components.GetCount(), 3);
    PL_TEST_STRING(analysis.m_Components[0].m_sName, "plNetworkedTransform");
    PL_TEST_INT(analysis.m_Components[0].m_uiObjects, 3);
    PL_TEST_DOUBLE(analysis.m_Components[0].m_fSentPerSecond, 140.0 * 60.0, 0.5);

    PL_TEST_INT(analysis.m_Rpcs.GetCount(), 1);
    PL_TEST_STRING(analysis.m_Rpcs[0].m_sObject, "Player");
    PL_TEST_DOUBLE(analysis.m_Rpcs[0].m_fMessagesPerSecond, 60.0, 0.01);

    PL_TEST_INT(analysis.m_Categories.GetCount(), 4);
    PL_TEST_STRING(analysis.m_Categories[0].m_sName, "Transform");

    // connections, worst round trip first
    PL_TEST_INT(analysis.m_Connections.GetCount(), 2);
    const Analysis::Connection& spiky = analysis.m_Connections[0];
    PL_TEST_INT(spiky.m_uiConnection, 1);
    PL_TEST_FLOAT(spiky.m_fMedianRttMs, 30.0f, 0.001f);
    PL_TEST_DOUBLE(spiky.m_fMaxRttTime, 5.0, 0.001);
    PL_TEST_BOOL(spiky.m_fJitterMs > 0.0f);
    const Analysis::Connection& lossy = analysis.m_Connections[1];
    PL_TEST_INT(lossy.m_uiPacketsLost, 60);
    PL_TEST_DOUBLE(lossy.m_fLossShare, 60.0 / 660.0, 0.0001);

    // findings: problems first, the budget before the loss
    PL_TEST_BOOL(analysis.m_Findings.GetCount() >= 7);
    PL_TEST_INT(analysis.m_Findings[0].m_Severity, plNetworkFindingSeverity::Problem);
    PL_TEST_BOOL(analysis.m_Findings[0].m_sTitle.StartsWith("The bandwidth budget held back 180 updates"));
    PL_TEST_DOUBLE(analysis.m_Findings[0].m_fFrom, 3.0, 0.001);
    PL_TEST_DOUBLE(analysis.m_Findings[0].m_fTo, 4.0, 0.001);
    PL_TEST_STRING(analysis.m_Findings[0].m_sRowKey, analysis.m_Objects[0].GetKey());
    PL_TEST_BOOL(analysis.m_Findings[1].m_sTitle.StartsWith("Connection 2 lost"));
    PL_TEST_INT(analysis.m_Findings.PeekBack().m_Severity, plNetworkFindingSeverity::Info);
    PL_TEST_BOOL(analysis.m_Findings.PeekBack().m_sTitle.StartsWith("Transport overhead is 67%"));

    const Analysis::Finding* pObject = FindFinding(analysis, "plNetworkedTransform on Crate_1 is 62%");
    if (PL_TEST_BOOL(pObject != nullptr))
    {
      PL_TEST_INT((int)pObject->m_Table, (int)Analysis::Table::Objects);
      PL_TEST_STRING(pObject->m_sRowKey, analysis.m_Objects[0].GetKey());
    }

    const Analysis::Finding* pType = FindFinding(analysis, "plNetworkedTransform on 3 objects");
    if (PL_TEST_BOOL(pType != nullptr))
      PL_TEST_STRING(pType->m_sRowKey, analysis.m_Components[0].GetKey());

    const Analysis::Finding* pSpike = FindFinding(analysis, "The round trip of Connection 1 reached 400 ms at 0:05");
    if (PL_TEST_BOOL(pSpike != nullptr))
    {
      PL_TEST_DOUBLE(pSpike->m_fFrom, 3.0, 0.001);
      PL_TEST_DOUBLE(pSpike->m_fTo, 8.0, 0.001);
    }

    PL_TEST_BOOL(FindFinding(analysis, "plWeaponComponent.Fire is called 60 times a second") != nullptr);
    PL_TEST_BOOL(FindFinding(analysis, "plHealthComponent") == nullptr);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A range")
  {
    // the first two seconds: steady traffic, nothing went wrong
    Analysis analysis;
    analysis.Analyze(capture, 0.0, 2.0);

    PL_TEST_INT(analysis.m_Seconds.GetCount(), 9);
    PL_TEST_DOUBLE(analysis.m_Summary.m_fDuration, 2.0, 0.001);
    PL_TEST_DOUBLE(analysis.m_Summary.m_fSentPerSecond, 158.0 * 60.0, 0.5);
    PL_TEST_INT(analysis.m_Summary.m_uiBudgetSkips, 0);
    PL_TEST_INT(analysis.m_Summary.m_uiPacketsLost, 0);
    PL_TEST_FLOAT(analysis.m_Summary.m_fMaxRttMs, 40.0f, 0.001f);

    PL_TEST_BOOL(FindFinding(analysis, "The bandwidth budget") == nullptr);
    PL_TEST_BOOL(FindFinding(analysis, "Connection 2 lost") == nullptr);
    PL_TEST_BOOL(FindFinding(analysis, "The round trip") == nullptr);
    PL_TEST_BOOL(FindFinding(analysis, "plWeaponComponent.Fire is called") != nullptr);

    // a range past the end analyses nothing
    analysis.Analyze(capture, 20.0, 30.0);
    PL_TEST_BOOL(analysis.m_Objects.IsEmpty());
    PL_TEST_BOOL(analysis.m_Findings.IsEmpty());
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "An empty capture")
  {
    plNetworkProfileCapture empty;
    Analysis analysis;
    analysis.Analyze(empty);
    PL_TEST_BOOL(analysis.m_Seconds.IsEmpty());
    PL_TEST_BOOL(analysis.m_Findings.IsEmpty());
    PL_TEST_DOUBLE(analysis.m_Summary.m_fSentPerSecond, 0.0, 0.0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A loaded capture analyses the same")
  {
    plStringBuilder sFile = plOSFile::GetTempDataFolder("plNetworkProfilerTest");
    sFile.AppendPath("Analysis.plNetCapture");
    PL_TEST_BOOL(capture.SaveFiles(sFile).Succeeded());

    plNetworkProfileCapture loaded;
    PL_TEST_BOOL(plNetworkProfileCapture::LoadFile(sFile, loaded).Succeeded());

    Analysis a, b;
    a.Analyze(capture);
    b.Analyze(loaded);
    PL_TEST_INT(a.m_Findings.GetCount(), b.m_Findings.GetCount());
    PL_TEST_DOUBLE(a.m_Summary.m_fSentPerSecond, b.m_Summary.m_fSentPerSecond, 0.001);
    PL_TEST_STRING(a.m_Objects[0].GetKey(), b.m_Objects[0].GetKey());
  }
}
