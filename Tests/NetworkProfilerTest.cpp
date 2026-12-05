#include "NetworkTestPCH.h"

#include <Foundation/IO/FileSystem/FileReader.h>
#include <Foundation/IO/FileSystem/FileWriter.h>
#include <Foundation/IO/OSFile.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <NetworkPlugin/Core/NetworkCommandLine.h>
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

PL_CREATE_SIMPLE_TEST(Network, Profiler)
{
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
