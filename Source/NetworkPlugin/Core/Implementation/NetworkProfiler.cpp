#include <NetworkPlugin/NetworkPluginPCH.h>

#include <Foundation/Algorithm/HashingUtils.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/IO/MemoryStream.h>
#include <Foundation/IO/OSFile.h>
#include <Foundation/Profiling/FrameMetrics.h>
#include <Foundation/Threading/Lock.h>
#include <Foundation/Threading/Mutex.h>
#include <Foundation/Types/UniquePtr.h>
#include <Foundation/Utilities/CommandLineOptions.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <NetworkPlugin/Core/Driver/DriverInterface.h>
#include <NetworkPlugin/Core/NetworkPeer.h>
#include <NetworkPlugin/Core/NetworkProfiler.h>
#include <atomic>

plCVarBool cvar_NetworkProfilerEnabled("Networking.Profiler.Enabled", false, plCVarFlags::Default,
  "Records what every network peer sends and receives, per tick, connection, object and RPC, over the last minute.");

namespace
{
  plCommandLineOptionPath opt_ProfileFile("network", "-net.profile",
    "Records the network traffic and writes the last minute of it to this file (.plNetCapture) when the session ends, with a JSON summary next to it.", "");

  constexpr plUInt32 s_uiFileMagic = 0x31434E50; // "PNC1"
  constexpr plUInt8 s_uiFileVersion = 1;
  constexpr plUInt32 s_uiMaxEntries = 60000;
  const plTime s_ConnectionLinger = plTime::MakeFromSeconds(5);

  struct KnownConnection
  {
    plUInt64 m_uiWireSent = 0;
    plUInt64 m_uiWireReceived = 0;
    plUInt32 m_uiLost = 0;
    bool m_bHasTotals = false;
    plTime m_LastSeen;
  };

  struct PeerState
  {
    plUInt64 m_uiPrivateSerial = 0;
    plNetworkProfileCapture m_Capture;
    plNetworkProfileSample m_Pending;
    plHashTable<plUInt32, plUInt32> m_PendingEntry; ///< (entry << 1 | received) -> index into m_Pending.m_Entries
    plHashTable<plUInt32, KnownConnection> m_Known;
    plTime m_Start;
    plUInt32 m_uiLastSkips = 0;
    bool m_bHasSkips = false;
  };

  plMutex s_Mutex;
  std::atomic<plUInt64> s_TrafficTab{0};

  plUInt64 RegisterEntries()
  {
    using Unit = plFrameMetrics::Unit;
    using View = plFrameMetrics::View;
    static const char* const rows[] = {
      "RPC A", "RPC B", "RPC C", "More RPCs",
      "Replica A", "Replica B", "Replica C", "More replicas",
      "Game A", "Game B", "Game C", "More game",
      "Other A", "Other B", "Other C", "More other"};
    static const plFrameMetrics::Column columns[] = {
      {"Sent bytes", Unit::Bytes, View::Stack},
      {"Received bytes", Unit::Bytes, View::Stack},
      {"Sent messages", Unit::Count, View::Heatmap},
      {"Received messages", Unit::Count, View::Heatmap}};

    return plFrameMetrics::Register("plasma.networking.entries", 1, "First entries per peer and class", "Entry", rows, columns, true);
  }

  // Called under s_Mutex. Keep each slot for the entire session, including
  // after peer destruction. Never send the key, name or underlying object ID.
  void SubmitEntries(PeerState& state)
  {
    struct Slot
    {
      plUInt64 m_uiPeer = 0;
      plUInt16 m_uiEntry = 0;
    };

    static plFrameMetricBinding binding;
    static plUInt64 uiLastHandle = 0;
    static plUInt64 uiNextPeer = 0;
    static Slot slots[4][3];
    const auto handle = binding.Resolve(RegisterEntries);
    if (!handle)
    {
      return;
    }

    if (handle != uiLastHandle)
    {
      for (auto& group : slots)
      {
        for (auto& slot : group)
        {
          slot = {};
        }
      }
      uiLastHandle = handle;
    }
    if (!state.m_uiPrivateSerial)
    {
      state.m_uiPrivateSerial = ++uiNextPeer;
    }

    plUInt64 totals[16][4] = {};
    for (const auto& sample : state.m_Pending.m_Entries)
    {
      const auto category = state.m_Capture.m_Entries[sample.m_uiEntry].m_Category;
      plUInt32 group = 3;
      switch (category)
      {
        case plNetworkTrafficCategory::Rpc:
          group = 0;
          break;
        case plNetworkTrafficCategory::Replication:
          group = 1;
          break;
        case plNetworkTrafficCategory::Game:
          group = 2;
          break;
        default:
          break;
      }

      plUInt32 index = 0;
      for (; index < 3; ++index)
      {
        auto& slot = slots[group][index];
        if (!slot.m_uiPeer)
        {
          slot = {state.m_uiPrivateSerial, sample.m_uiEntry};
          break;
        }
        if (slot.m_uiPeer == state.m_uiPrivateSerial && slot.m_uiEntry == sample.m_uiEntry)
        {
          break;
        }
      }

      auto& row = totals[group * 4 + index];
      const plUInt32 direction = sample.m_bReceived ? 1 : 0;
      row[direction] += sample.m_uiBytes;
      row[direction + 2] += sample.m_uiMessages;
    }

    for (plUInt32 row = 0; row < 16; ++row)
    {
      if (totals[row][2] || totals[row][3])
      {
        plFrameMetrics::Add(handle, row, totals[row]);
      }
    }
  }

  plUInt64 RegisterTransport()
  {
    using Unit = plFrameMetrics::Unit;
    using View = plFrameMetrics::View;
    static const char* const rows[] = {"All peers"};
    static const plFrameMetrics::Column columns[] = {
      {"Wire sent", Unit::Bytes, View::Chart},
      {"Wire received", Unit::Bytes, View::Chart},
      {"Packets lost", Unit::Count, View::Chart},
      {"Budget skips", Unit::Count, View::Chart}};

    return plFrameMetrics::Register("plasma.networking.transport", 1, "Transport per frame", "Scope", rows, columns, true);
  }

  void CountTraffic(plUInt64 uiHandle, plUInt8 uiType, plUInt32 uiLength, bool bReceived, plUInt32 uiCopies)
  {
    if (!plFrameMetrics::Generation() || !uiCopies)
    {
      return;
    }

    // Classify only the discriminator. Never inspect the message body for attribution.
    plNetworkProfileCapture::EntryId unused;
    const auto category = plNetworkProfiler::ClassifyMessage({&uiType, 1}, unused);
    const plUInt64 uiBytes = static_cast<plUInt64>(uiLength) * uiCopies;
    const plUInt64 values[] = {
      bReceived ? 0 : uiBytes, bReceived ? uiBytes : 0,
      bReceived ? 0u : uiCopies, bReceived ? uiCopies : 0u};

    plFrameMetrics::Add(uiHandle, category, values);
  }

  plHashTable<const plNetworkPeer*, plUniquePtr<PeerState>> s_Peers;

  const plString& CaptureFile()
  {
    static const plString s_sFile = opt_ProfileFile.GetOptionValue(plCommandLineOption::LogMode::AlwaysIfSpecified);
    return s_sFile;
  }

  bool IsClientPeer(const plNetworkPeer* pPeer)
  {
    return pPeer->m_Role == plNetworkRoleEnum::Client;
  }

  plStringView RoleName(const plNetworkPeer* pPeer)
  {
    switch (pPeer->m_Role)
    {
      case plNetworkRoleEnum::Client:
        return "client";
      case plNetworkRoleEnum::Host:
        return "host";
      default:
        return "server";
    }
  }

  PeerState& GetState(const plNetworkPeer* pPeer)
  {
    plUniquePtr<PeerState>* pState = nullptr;
    if (s_Peers.TryGetValue(pPeer, pState))
      return **pState;

    plUniquePtr<PeerState> state = PL_DEFAULT_NEW(PeerState);
    state->m_Start = plTime::Now();
    state->m_Capture.m_sRole = RoleName(pPeer);
    state->m_Capture.m_sInstance = plCommandLineUtils::GetGlobalInstance()->GetStringOption("-instance");
    PeerState& ref = *state;
    s_Peers.Insert(pPeer, std::move(state));
    return ref;
  }

  plNetworkProfileConnectionSample& GetConnection(PeerState& ref_state, plUInt32 uiConnection)
  {
    for (plNetworkProfileConnectionSample& connection : ref_state.m_Pending.m_Connections)
    {
      if (connection.m_uiConnection == uiConnection)
        return connection;
    }

    plNetworkProfileConnectionSample& connection = ref_state.m_Pending.m_Connections.ExpandAndGetRef();
    connection.m_uiConnection = uiConnection;
    return connection;
  }

  void AddEntryBytes(PeerState& ref_state, plArrayPtr<const plUInt8> message, bool bReceived, plUInt32 uiCopies)
  {
    plNetworkProfileCapture::EntryId id;
    const plNetworkTrafficCategory::Enum category = plNetworkProfiler::ClassifyMessage(message, id);
    const plUInt16 uiEntry = ref_state.m_Capture.GetOrAddEntry(id, category);

    const plUInt32 uiKey = (static_cast<plUInt32>(uiEntry) << 1) | (bReceived ? 1u : 0u);
    plUInt32 uiIndex = 0;
    if (!ref_state.m_PendingEntry.TryGetValue(uiKey, uiIndex))
    {
      uiIndex = ref_state.m_Pending.m_Entries.GetCount();
      plNetworkProfileEntrySample& sample = ref_state.m_Pending.m_Entries.ExpandAndGetRef();
      sample.m_uiEntry = uiEntry;
      sample.m_bReceived = bReceived;
      ref_state.m_PendingEntry.Insert(uiKey, uiIndex);
    }

    plNetworkProfileEntrySample& sample = ref_state.m_Pending.m_Entries[uiIndex];
    sample.m_uiBytes += message.GetCount() * uiCopies;
    sample.m_uiMessages += uiCopies;
  }

  plUInt32 ReadUInt32(plArrayPtr<const plUInt8> message, plUInt32 uiOffset)
  {
    if (message.GetCount() < uiOffset + 4)
      return 0;

    plUInt32 uiValue = 0;
    plMemoryUtils::Copy(reinterpret_cast<plUInt8*>(&uiValue), message.GetPtr() + uiOffset, 4);
    return uiValue;
  }

  void AppendJsonString(plStringBuilder& inout_sJson, plStringView sText)
  {
    inout_sJson.Append("\"");
    for (auto it = sText.GetIteratorFront(); it.IsValid(); ++it)
    {
      const plUInt32 c = it.GetCharacter();
      if (c == '"' || c == '\\')
      {
        const char szEscaped[3] = {'\\', static_cast<char>(c), 0};
        inout_sJson.Append(szEscaped);
      }
      else if (c < 0x20)
      {
        inout_sJson.AppendFormat("\\u{}", plArgU(c, 4, true, 16));
      }
      else
      {
        inout_sJson.Append(c);
      }
    }
    inout_sJson.Append("\"");
  }

  void AppendTopEntries(plStringBuilder& inout_sJson, const plNetworkProfileCapture& capture, double fSeconds, bool bReceived, plUInt32 uiCount, double fDivideBy, plStringView sValueName)
  {
    plHybridArray<plNetworkProfileCapture::Total, 16> totals;
    capture.GetTopEntries(fSeconds, bReceived, uiCount, totals);

    plUInt64 uiAll = 0;
    {
      plHybridArray<plNetworkProfileCapture::Total, 64> all;
      capture.GetTopEntries(fSeconds, bReceived, 0xFFFFFFFFu, all);
      for (const auto& total : all)
        uiAll += total.m_uiBytes;
    }

    inout_sJson.Append("[");
    for (plUInt32 i = 0; i < totals.GetCount(); ++i)
    {
      const plNetworkProfileEntry& entry = capture.m_Entries[totals[i].m_uiEntry];
      inout_sJson.Append(i == 0 ? "{\"category\":" : ",{\"category\":");
      AppendJsonString(inout_sJson, plNetworkTrafficCategory::GetName(entry.m_Category));
      inout_sJson.Append(",\"name\":");
      AppendJsonString(inout_sJson, entry.m_sName);
      inout_sJson.Append(",\"object\":");
      AppendJsonString(inout_sJson, entry.m_sObject);
      inout_sJson.AppendFormat(",\"{}\":{},\"messages\":{},\"share\":{}}", sValueName, plArgF(static_cast<double>(totals[i].m_uiBytes) / fDivideBy, 0),
        totals[i].m_uiMessages, plArgF(uiAll > 0 ? static_cast<double>(totals[i].m_uiBytes) / static_cast<double>(uiAll) : 0.0, 3));
    }
    inout_sJson.Append("]");
  }
} // namespace

//////////////////////////////////////////////////////////////////////////

plStringView plNetworkTrafficCategory::GetName(Enum category)
{
  switch (category)
  {
    case Protocol:
      return "Protocol";
    case Time:
      return "Time";
    case Level:
      return "Level";
    case Spawn:
      return "Spawn";
    case Replication:
      return "Replication";
    case Transform:
      return "Transform";
    case Prediction:
      return "Prediction";
    case Rpc:
      return "RPC";
    case Game:
      return "Game";
    default:
      return "Other";
  }
}

//////////////////////////////////////////////////////////////////////////
// Capture

void plNetworkProfileCapture::Clear()
{
  m_Entries.Clear();
  m_Samples.Clear();
  m_EntryByKey.Clear();
  m_EntryIds.Clear();
}

void plNetworkProfileCapture::AddSample(plNetworkProfileSample&& sample)
{
  m_Samples.PushBack(std::move(sample));

  const double fOldest = m_Samples.PeekBack().m_fTime - m_Window.GetSeconds();
  while (m_Samples.GetCount() > 1 && m_Samples.PeekFront().m_fTime < fOldest)
    m_Samples.PopFront();
}

double plNetworkProfileCapture::GetDuration() const
{
  if (m_Samples.GetCount() < 2)
    return 0.0;

  return m_Samples.PeekBack().m_fTime - m_Samples.PeekFront().m_fTime;
}

plUInt16 plNetworkProfileCapture::GetOrAddEntry(const EntryId& id, plNetworkTrafficCategory::Enum category)
{
  EntryId key = id;
  if (m_Entries.GetCount() >= s_uiMaxEntries)
  {
    // too many objects: what follows shares one entry per message ID
    key.m_uiNetID = 0;
    key.m_uiRpcID = 0;
  }

  const plUInt64 uiHash = plHashingUtils::xxHash64(&key.m_uiNetID, sizeof(plUInt32), plHashingUtils::xxHash64(&key.m_uiRpcID, sizeof(plUInt32), key.m_uiMessageID));

  plUInt16 uiEntry = 0;
  if (m_EntryByKey.TryGetValue(uiHash, uiEntry))
    return uiEntry;

  if (m_Entries.GetCount() >= 0xFFFF)
    return 0;

  uiEntry = static_cast<plUInt16>(m_Entries.GetCount());
  plNetworkProfileEntry& entry = m_Entries.ExpandAndGetRef();
  entry.m_Category = category;
  m_EntryIds.PushBack(key);
  m_EntryByKey.Insert(uiHash, uiEntry);
  return uiEntry;
}

void plNetworkProfileCapture::GetTopEntries(double fSeconds, bool bReceived, plUInt32 uiCount, plDynamicArray<Total>& out_totals) const
{
  out_totals.Clear();
  if (m_Samples.IsEmpty())
    return;

  plDynamicArray<Total> totals;
  totals.SetCount(m_Entries.GetCount());
  for (plUInt32 i = 0; i < totals.GetCount(); ++i)
    totals[i].m_uiEntry = static_cast<plUInt16>(i);

  const double fFrom = fSeconds > 0.0 ? m_Samples.PeekBack().m_fTime - fSeconds : -1.0;
  for (plUInt32 s = m_Samples.GetCount(); s-- > 0;)
  {
    const plNetworkProfileSample& sample = m_Samples[s];
    if (sample.m_fTime < fFrom)
      break;

    for (const plNetworkProfileEntrySample& entry : sample.m_Entries)
    {
      if (entry.m_bReceived != bReceived || entry.m_uiEntry >= totals.GetCount())
        continue;

      totals[entry.m_uiEntry].m_uiBytes += entry.m_uiBytes;
      totals[entry.m_uiEntry].m_uiMessages += entry.m_uiMessages;
    }
  }

  totals.Sort([](const Total& a, const Total& b)
    { return a.m_uiBytes > b.m_uiBytes; });

  for (const Total& total : totals)
  {
    if (total.m_uiBytes == 0 || out_totals.GetCount() >= uiCount)
      break;
    out_totals.PushBack(total);
  }
}

void plNetworkProfileCapture::GetBytesPerSecond(plDynamicArray<plUInt32>& out_sent, plDynamicArray<plUInt32>& out_received) const
{
  out_sent.Clear();
  out_received.Clear();
  if (m_Samples.IsEmpty())
    return;

  const double fLast = m_Samples.PeekBack().m_fTime;
  const plInt64 iLastSecond = static_cast<plInt64>(plMath::Floor(fLast));
  const plInt64 iFirstSecond = plMath::Max<plInt64>(static_cast<plInt64>(plMath::Floor(m_Samples.PeekFront().m_fTime)), iLastSecond - static_cast<plInt64>(m_Window.GetSeconds()));
  const plUInt32 uiSeconds = static_cast<plUInt32>(iLastSecond - iFirstSecond);
  if (uiSeconds == 0)
    return;

  out_sent.SetCount(uiSeconds);
  out_received.SetCount(uiSeconds);

  for (const plNetworkProfileSample& sample : m_Samples)
  {
    const plInt64 iSecond = static_cast<plInt64>(plMath::Floor(sample.m_fTime));
    if (iSecond < iFirstSecond || iSecond >= iLastSecond)
      continue;

    const plUInt32 uiIndex = static_cast<plUInt32>(iSecond - iFirstSecond);
    for (const plNetworkProfileConnectionSample& connection : sample.m_Connections)
    {
      out_sent[uiIndex] += connection.m_uiBytesSent;
      out_received[uiIndex] += connection.m_uiBytesReceived;
    }
  }
}

plNetworkProfileCapture::Totals plNetworkProfileCapture::GetTotals() const
{
  Totals totals;
  double fRttSum = 0.0;
  plUInt64 uiRttCount = 0;

  for (const plNetworkProfileSample& sample : m_Samples)
  {
    totals.m_uiBudgetSkips += sample.m_uiBudgetSkips;
    for (const plNetworkProfileConnectionSample& connection : sample.m_Connections)
    {
      totals.m_uiBytesSent += connection.m_uiBytesSent;
      totals.m_uiBytesReceived += connection.m_uiBytesReceived;
      totals.m_uiWireBytesSent += connection.m_uiWireBytesSent;
      totals.m_uiWireBytesReceived += connection.m_uiWireBytesReceived;
      totals.m_uiMessagesSent += connection.m_uiMessagesSent;
      totals.m_uiMessagesReceived += connection.m_uiMessagesReceived;
      totals.m_uiPacketsLost += connection.m_uiPacketsLost;

      if (connection.m_fRttMs > 0.0f)
      {
        totals.m_fMaxRttMs = plMath::Max(totals.m_fMaxRttMs, connection.m_fRttMs);
        fRttSum += connection.m_fRttMs;
        ++uiRttCount;
      }
    }
  }

  totals.m_fAverageRttMs = uiRttCount > 0 ? static_cast<float>(fRttSum / static_cast<double>(uiRttCount)) : 0.0f;
  return totals;
}

plResult plNetworkProfileCapture::Save(plStreamWriter& inout_stream) const
{
  inout_stream << s_uiFileMagic;
  inout_stream << s_uiFileVersion;
  PL_SUCCEED_OR_RETURN(inout_stream.WriteString(m_sRole));
  PL_SUCCEED_OR_RETURN(inout_stream.WriteString(m_sInstance));
  inout_stream << m_Window.GetSeconds();

  inout_stream << m_Entries.GetCount();
  for (const plNetworkProfileEntry& entry : m_Entries)
  {
    inout_stream << static_cast<plUInt8>(entry.m_Category);
    PL_SUCCEED_OR_RETURN(inout_stream.WriteString(entry.m_sName));
    PL_SUCCEED_OR_RETURN(inout_stream.WriteString(entry.m_sObject));
  }

  inout_stream << m_Samples.GetCount();
  for (const plNetworkProfileSample& sample : m_Samples)
  {
    inout_stream << sample.m_fTime;
    inout_stream << sample.m_uiBudgetSkips;

    inout_stream << static_cast<plUInt16>(sample.m_Connections.GetCount());
    for (const plNetworkProfileConnectionSample& connection : sample.m_Connections)
    {
      inout_stream << connection.m_uiConnection;
      inout_stream << connection.m_uiBytesSent;
      inout_stream << connection.m_uiBytesReceived;
      inout_stream << connection.m_uiWireBytesSent;
      inout_stream << connection.m_uiWireBytesReceived;
      inout_stream << connection.m_uiMessagesSent;
      inout_stream << connection.m_uiMessagesReceived;
      inout_stream << connection.m_fRttMs;
      inout_stream << connection.m_uiPacketsLost;
    }

    inout_stream << static_cast<plUInt16>(sample.m_Entries.GetCount());
    for (const plNetworkProfileEntrySample& entry : sample.m_Entries)
    {
      inout_stream << entry.m_uiEntry;
      inout_stream << entry.m_bReceived;
      inout_stream << entry.m_uiBytes;
      inout_stream << entry.m_uiMessages;
    }
  }

  return PL_SUCCESS;
}

plResult plNetworkProfileCapture::Load(plStreamReader& inout_stream)
{
  Clear();

  plUInt32 uiMagic = 0;
  plUInt8 uiVersion = 0;
  inout_stream >> uiMagic;
  inout_stream >> uiVersion;
  if (uiMagic != s_uiFileMagic || uiVersion != s_uiFileVersion)
    return PL_FAILURE;

  PL_SUCCEED_OR_RETURN(inout_stream.ReadString(m_sRole));
  PL_SUCCEED_OR_RETURN(inout_stream.ReadString(m_sInstance));

  double fWindow = 0.0;
  inout_stream >> fWindow;
  m_Window = plTime::MakeFromSeconds(fWindow);

  plUInt32 uiEntries = 0;
  inout_stream >> uiEntries;
  if (uiEntries > 0xFFFF)
    return PL_FAILURE;

  m_Entries.SetCount(uiEntries);
  for (plNetworkProfileEntry& entry : m_Entries)
  {
    plUInt8 uiCategory = 0;
    inout_stream >> uiCategory;
    entry.m_Category = static_cast<plNetworkTrafficCategory::Enum>(plMath::Min<plUInt8>(uiCategory, plNetworkTrafficCategory::Other));
    PL_SUCCEED_OR_RETURN(inout_stream.ReadString(entry.m_sName));
    PL_SUCCEED_OR_RETURN(inout_stream.ReadString(entry.m_sObject));
    entry.m_bResolved = true;
  }

  plUInt32 uiSamples = 0;
  inout_stream >> uiSamples;
  for (plUInt32 s = 0; s < uiSamples; ++s)
  {
    plNetworkProfileSample& sample = m_Samples.ExpandAndGetRef();
    inout_stream >> sample.m_fTime;
    inout_stream >> sample.m_uiBudgetSkips;

    plUInt16 uiConnections = 0;
    inout_stream >> uiConnections;
    sample.m_Connections.SetCount(uiConnections);
    for (plNetworkProfileConnectionSample& connection : sample.m_Connections)
    {
      inout_stream >> connection.m_uiConnection;
      inout_stream >> connection.m_uiBytesSent;
      inout_stream >> connection.m_uiBytesReceived;
      inout_stream >> connection.m_uiWireBytesSent;
      inout_stream >> connection.m_uiWireBytesReceived;
      inout_stream >> connection.m_uiMessagesSent;
      inout_stream >> connection.m_uiMessagesReceived;
      inout_stream >> connection.m_fRttMs;
      inout_stream >> connection.m_uiPacketsLost;
    }

    plUInt16 uiSampleEntries = 0;
    inout_stream >> uiSampleEntries;
    sample.m_Entries.SetCount(uiSampleEntries);
    for (plNetworkProfileEntrySample& entry : sample.m_Entries)
    {
      inout_stream >> entry.m_uiEntry;
      inout_stream >> entry.m_bReceived;
      inout_stream >> entry.m_uiBytes;
      inout_stream >> entry.m_uiMessages;
      if (entry.m_uiEntry >= uiEntries)
        return PL_FAILURE;
    }
  }

  return PL_SUCCESS;
}

void plNetworkProfileCapture::WriteSummaryJson(plStringBuilder& out_sJson) const
{
  const Totals totals = GetTotals();
  const double fDuration = plMath::Max(GetDuration(), 0.001);

  plHybridArray<plUInt32, 64> sent, received;
  GetBytesPerSecond(sent, received);
  plUInt32 uiPeakSent = 0, uiPeakReceived = 0;
  for (plUInt32 i = 0; i < sent.GetCount(); ++i)
  {
    uiPeakSent = plMath::Max(uiPeakSent, sent[i]);
    uiPeakReceived = plMath::Max(uiPeakReceived, received[i]);
  }

  const plUInt64 uiWire = totals.m_uiWireBytesSent + totals.m_uiWireBytesReceived;
  const plUInt64 uiPayload = totals.m_uiBytesSent + totals.m_uiBytesReceived;
  const double fOverhead = uiWire > uiPayload ? static_cast<double>(uiWire - uiPayload) / static_cast<double>(uiWire) : 0.0;

  out_sJson.Clear();
  out_sJson.Append("{\"instance\":");
  AppendJsonString(out_sJson, m_sInstance);
  out_sJson.Append(",\"role\":");
  AppendJsonString(out_sJson, m_sRole);
  out_sJson.AppendFormat(",\"seconds\":{},\"samples\":{},\"bytesSent\":{},\"bytesReceived\":{},\"wireBytesSent\":{},\"wireBytesReceived\":{}",
    plArgF(GetDuration(), 2), m_Samples.GetCount(), totals.m_uiBytesSent, totals.m_uiBytesReceived, totals.m_uiWireBytesSent, totals.m_uiWireBytesReceived);
  out_sJson.AppendFormat(",\"messagesSent\":{},\"messagesReceived\":{},\"overheadShare\":{},\"averageSentBytesPerSecond\":{},\"peakSentBytesPerSecond\":{},\"peakReceivedBytesPerSecond\":{}",
    totals.m_uiMessagesSent, totals.m_uiMessagesReceived, plArgF(fOverhead, 3), plArgF(static_cast<double>(totals.m_uiBytesSent) / fDuration, 0), uiPeakSent, uiPeakReceived);
  out_sJson.AppendFormat(",\"budgetSkips\":{},\"packetsLost\":{},\"averageRttMs\":{},\"maxRttMs\":{}", totals.m_uiBudgetSkips, totals.m_uiPacketsLost,
    plArgF(totals.m_fAverageRttMs, 1), plArgF(totals.m_fMaxRttMs, 1));

  out_sJson.Append(",\"topSent\":");
  AppendTopEntries(out_sJson, *this, 0.0, false, 10, 1.0, "bytes");
  out_sJson.Append(",\"topReceived\":");
  AppendTopEntries(out_sJson, *this, 0.0, true, 10, 1.0, "bytes");
  out_sJson.Append("}");
}

plResult plNetworkProfileCapture::SaveFiles(plStringView sFile) const
{
  plStringBuilder sPath = sFile;
  sPath.MakeCleanPath();
  PL_SUCCEED_OR_RETURN(plOSFile::CreateDirectoryStructure(sPath.GetFileDirectory()));

  // OS paths: the file may be anywhere, not only in a mounted data directory
  {
    plMemoryStreamContainerStorage<plDynamicArray<plUInt8>> storage;
    plMemoryStreamWriter writer(&storage);
    PL_SUCCEED_OR_RETURN(Save(writer));

    plOSFile file;
    PL_SUCCEED_OR_RETURN(file.Open(sPath, plFileOpenMode::Write));
    PL_SUCCEED_OR_RETURN(file.Write(storage.GetData(), storage.GetStorageSize64()));
  }

  plStringBuilder sJson;
  WriteSummaryJson(sJson);

  sPath.ChangeFileExtension("json");
  plOSFile file;
  PL_SUCCEED_OR_RETURN(file.Open(sPath, plFileOpenMode::Write));
  return file.Write(sJson.GetData(), sJson.GetElementCount());
}

plResult plNetworkProfileCapture::LoadFile(plStringView sFile, plNetworkProfileCapture& out_capture)
{
  plDynamicArray<plUInt8> content;
  {
    plOSFile file;
    PL_SUCCEED_OR_RETURN(file.Open(sFile, plFileOpenMode::Read));
    file.ReadAll(content);
  }

  plRawMemoryStreamReader reader(content.GetData(), content.GetCount());
  return out_capture.Load(reader);
}

//////////////////////////////////////////////////////////////////////////
// Profiler

bool plNetworkProfiler::IsEnabled()
{
  return cvar_NetworkProfilerEnabled.GetValue() || !CaptureFile().IsEmpty();
}

void plNetworkProfiler::SetEnabled(bool bEnabled)
{
  cvar_NetworkProfilerEnabled = bEnabled;
}

plString plNetworkProfiler::GetCaptureFile()
{
  return CaptureFile();
}

plString plNetworkProfiler::GetMessageName(plUInt8 uiMessageID)
{
  switch (uiMessageID)
  {
    case plNetworkMessageIDs::Handshake:
      return "Handshake";
    case plNetworkMessageIDs::HandshakeReply:
      return "HandshakeReply";
    case plNetworkMessageIDs::ObjectReplicate:
      return "ObjectReplicate";
    case plNetworkMessageIDs::ObjectReplicatePart:
      return "ObjectReplicatePart";
    case plNetworkMessageIDs::ObjectSpawn:
      return "ObjectSpawn";
    case plNetworkMessageIDs::ObjectSpawnPart:
      return "ObjectSpawnPart";
    case plNetworkMessageIDs::ObjectDespawn:
      return "ObjectDespawn";
    case plNetworkMessageIDs::ObjectRole:
      return "ObjectRole";
    case plNetworkMessageIDs::ObjectRpc:
      return "ObjectRpc";
    case plNetworkMessageIDs::TimeSync:
      return "TimeSync";
    case plNetworkMessageIDs::TimeSyncResponse:
      return "TimeSyncResponse";
    case plNetworkMessageIDs::Disconnect:
      return "Disconnect";
    case plNetworkMessageIDs::Reconnect:
      return "Reconnect";
    case plNetworkMessageIDs::ReconnectResponse:
      return "ReconnectResponse";
    case plNetworkMessageIDs::ServerRewind:
      return "ServerRewind";
    case plNetworkMessageIDs::LevelLoad:
      return "LevelLoad";
    case plNetworkMessageIDs::LevelLoadComplete:
      return "LevelLoadComplete";
    case plNetworkMessageIDs::LevelStart:
      return "LevelStart";
    case plNetworkMessageIDs::PredictedInput:
      return "PredictedInput";
    case plNetworkMessageIDs::CharacterSetOwner:
      return "CharacterSetOwner";
    case plNetworkMessageIDs::PredictedStateAck:
      return "PredictedStateAck";
    case plNetworkMessageIDs::TransformState:
      return "TransformState";
    default:
    {
      plStringBuilder sName;
      sName.SetFormat("Message {}", uiMessageID);
      return sName;
    }
  }
}

plNetworkTrafficCategory::Enum plNetworkProfiler::ClassifyMessage(plArrayPtr<const plUInt8> message, plNetworkProfileCapture::EntryId& out_id)
{
  out_id = {};
  if (message.IsEmpty())
    return plNetworkTrafficCategory::Other;

  out_id.m_uiMessageID = message[0];

  switch (message[0])
  {
    case plNetworkMessageIDs::Handshake:
    case plNetworkMessageIDs::HandshakeReply:
    case plNetworkMessageIDs::Disconnect:
    case plNetworkMessageIDs::Reconnect:
    case plNetworkMessageIDs::ReconnectResponse:
    case plNetworkMessageIDs::ServerRewind:
      return plNetworkTrafficCategory::Protocol;

    case plNetworkMessageIDs::TimeSync:
    case plNetworkMessageIDs::TimeSyncResponse:
      return plNetworkTrafficCategory::Time;

    case plNetworkMessageIDs::LevelLoad:
    case plNetworkMessageIDs::LevelLoadComplete:
    case plNetworkMessageIDs::LevelStart:
      return plNetworkTrafficCategory::Level;

    case plNetworkMessageIDs::ObjectSpawn:
    case plNetworkMessageIDs::ObjectDespawn:
    case plNetworkMessageIDs::ObjectRole:
      out_id.m_uiNetID = ReadUInt32(message, 1);
      return plNetworkTrafficCategory::Spawn;

    case plNetworkMessageIDs::ObjectSpawnPart:
      return plNetworkTrafficCategory::Spawn;

    case plNetworkMessageIDs::ObjectReplicate:
      // the sender's client ID, then the component's net ID
      out_id.m_uiNetID = ReadUInt32(message, 5);
      return plNetworkTrafficCategory::Replication;

    case plNetworkMessageIDs::ObjectReplicatePart:
      return plNetworkTrafficCategory::Replication;

    case plNetworkMessageIDs::ObjectRpc:
      out_id.m_uiRpcID = ReadUInt32(message, 1);
      out_id.m_uiNetID = ReadUInt32(message, 5);
      return plNetworkTrafficCategory::Rpc;

    case plNetworkMessageIDs::TransformState:
      out_id.m_uiNetID = ReadUInt32(message, 1);
      return plNetworkTrafficCategory::Transform;

    case plNetworkMessageIDs::PredictedInput:
    case plNetworkMessageIDs::PredictedStateAck:
    case plNetworkMessageIDs::CharacterSetOwner:
      out_id.m_uiNetID = ReadUInt32(message, 1);
      return plNetworkTrafficCategory::Prediction;

    default:
      return message[0] >= plNetworkMessageIDs::UserMessageStart ? plNetworkTrafficCategory::Game : plNetworkTrafficCategory::Other;
  }
}

plUInt64 plNetworkProfiler::RegisterTrafficTab()
{
#if PL_ENABLED(PL_NETWORK_PROFILER)
  using Unit = plFrameMetrics::Unit;
  using View = plFrameMetrics::View;
  static const char* const rows[] = {
    "Protocol", "Time", "Level", "Spawn", "Replication", "Transform", "Prediction", "RPC", "Game", "Other"};
  static_assert(PL_ARRAY_SIZE(rows) == plNetworkTrafficCategory::Count);

  static const plFrameMetrics::Column metrics[] = {
    {"Sent bytes", Unit::Bytes, View::Stack},
    {"Received bytes", Unit::Bytes, View::Stack},
    {"Sent messages", Unit::Count, View::Heatmap},
    {"Received messages", Unit::Count, View::Heatmap}};

  const auto handle = plFrameMetrics::Register("plasma.networking.traffic", 2, "Traffic per frame", "Category", rows, metrics, true);
  s_TrafficTab.store(handle, std::memory_order_relaxed);
  return handle;
#else
  return 0;
#endif
}

void plNetworkProfiler::RecordSend(const plNetworkPeer* pPeer, plArrayPtr<const plUInt8> message, bool bToServer, plArrayPtr<const plNetworkConnection> targets)
{
  if (pPeer == nullptr || message.IsEmpty())
  {
    return;
  }

  if (const auto handle = s_TrafficTab.load(std::memory_order_relaxed))
  {
    const plUInt32 uiCopies = bToServer || IsClientPeer(pPeer) ? 1u : targets.GetCount();
    CountTraffic(handle, message[0], message.GetCount(), false, uiCopies);
  }

  if (!IsEnabled())
  {
    return;
  }

  PL_LOCK(s_Mutex);
  PeerState& state = GetState(pPeer);
  const plTime now = plTime::Now();

  if (bToServer || IsClientPeer(pPeer))
  {
    plNetworkProfileConnectionSample& connection = GetConnection(state, plNetworkProfileConnectionSample::ServerConnection);
    connection.m_uiBytesSent += message.GetCount();
    ++connection.m_uiMessagesSent;
    state.m_Known[plNetworkProfileConnectionSample::ServerConnection].m_LastSeen = now;
    AddEntryBytes(state, message, false, 1);
    return;
  }

  for (const plNetworkConnection& target : targets)
  {
    plNetworkProfileConnectionSample& connection = GetConnection(state, target.m_uiConnectionID);
    connection.m_uiBytesSent += message.GetCount();
    ++connection.m_uiMessagesSent;
    state.m_Known[target.m_uiConnectionID].m_LastSeen = now;
  }

  AddEntryBytes(state, message, false, targets.GetCount());
}

void plNetworkProfiler::RecordReceive(const plNetworkPeer* pPeer, const plNetworkConnection& sender, plArrayPtr<const plUInt8> message)
{
  if (pPeer == nullptr || message.IsEmpty())
  {
    return;
  }

  if (const auto handle = s_TrafficTab.load(std::memory_order_relaxed))
  {
    CountTraffic(handle, message[0], message.GetCount(), true, 1);
  }

  if (!IsEnabled())
  {
    return;
  }

  PL_LOCK(s_Mutex);
  PeerState& state = GetState(pPeer);

  const plUInt32 uiConnection = IsClientPeer(pPeer) ? plNetworkProfileConnectionSample::ServerConnection : sender.m_uiConnectionID;
  plNetworkProfileConnectionSample& connection = GetConnection(state, uiConnection);
  connection.m_uiBytesReceived += message.GetCount();
  ++connection.m_uiMessagesReceived;
  state.m_Known[uiConnection].m_LastSeen = plTime::Now();

  AddEntryBytes(state, message, true, 1);
}

void plNetworkProfiler::EndTick(const plNetworkPeer* pPeer, plUInt32 uiBudgetSkipsTotal, const NameResolver& resolver)
{
  if (!IsEnabled() || pPeer == nullptr)
    return;

  PL_LOCK(s_Mutex);
  PeerState& state = GetState(pPeer);
  const plTime now = plTime::Now();

  // the transport's view of every connection that was active in the last few seconds
  plNetworkDriverInterface* pDriver = pPeer->GetDriver();
  for (auto it = state.m_Known.GetIterator(); it.IsValid();)
  {
    if (now - it.Value().m_LastSeen > s_ConnectionLinger)
    {
      it = state.m_Known.Remove(it);
      continue;
    }

    plNetworkProfileConnectionSample& connection = GetConnection(state, it.Key());
    if (pDriver != nullptr)
    {
      plNetworkConnection target;
      target.m_uiConnectionID = it.Key();
      const plNetworkStats stats = it.Key() == plNetworkProfileConnectionSample::ServerConnection ? pDriver->GetStats() : pDriver->GetStats(target);

      KnownConnection& known = it.Value();
      if (known.m_bHasTotals)
      {
        connection.m_uiWireBytesSent = static_cast<plUInt32>(stats.m_uiTotalBytesSent >= known.m_uiWireSent ? stats.m_uiTotalBytesSent - known.m_uiWireSent : 0);
        connection.m_uiWireBytesReceived = static_cast<plUInt32>(stats.m_uiTotalBytesReceived >= known.m_uiWireReceived ? stats.m_uiTotalBytesReceived - known.m_uiWireReceived : 0);
        connection.m_uiPacketsLost = stats.m_uiTotalPacketsLost >= known.m_uiLost ? stats.m_uiTotalPacketsLost - known.m_uiLost : 0;
      }

      known.m_uiWireSent = stats.m_uiTotalBytesSent;
      known.m_uiWireReceived = stats.m_uiTotalBytesReceived;
      known.m_uiLost = stats.m_uiTotalPacketsLost;
      known.m_bHasTotals = true;
      connection.m_fRttMs = stats.m_fRountTripTime;
    }

    ++it;
  }

  if (state.m_bHasSkips && uiBudgetSkipsTotal >= state.m_uiLastSkips)
    state.m_Pending.m_uiBudgetSkips = uiBudgetSkipsTotal - state.m_uiLastSkips;
  state.m_uiLastSkips = uiBudgetSkipsTotal;
  state.m_bHasSkips = true;

  // names for the entries that moved bytes in this tick and have none yet
  for (const plNetworkProfileEntrySample& sample : state.m_Pending.m_Entries)
  {
    plNetworkProfileEntry& entry = state.m_Capture.m_Entries[sample.m_uiEntry];
    if (entry.m_bResolved)
      continue;

    const plNetworkProfileCapture::EntryId id = state.m_Capture.GetEntryId(sample.m_uiEntry);

    plStringBuilder sName, sObject;
    if (resolver.IsValid() && (id.m_uiNetID != 0 || id.m_uiRpcID != 0))
      resolver(entry.m_Category, id.m_uiNetID, id.m_uiRpcID, sName, sObject);

    // what the world does not know (yet) keeps the message's name and the net ID; it is asked again next time
    entry.m_bResolved = !sName.IsEmpty() && (!sObject.IsEmpty() || id.m_uiNetID == 0);
    if (sName.IsEmpty())
      sName = GetMessageName(id.m_uiMessageID);
    if (sObject.IsEmpty() && id.m_uiNetID != 0)
      sObject.SetFormat("#{}", id.m_uiNetID);
    if (id.m_uiNetID == 0 && id.m_uiRpcID == 0)
      entry.m_bResolved = true;

    entry.m_sName = sName;
    entry.m_sObject = sObject;
  }

  state.m_Pending.m_fTime = (now - state.m_Start).GetSeconds();
#if PL_ENABLED(PL_NETWORK_PROFILER)
  static const bool bEntries = plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Entries", false);
  if (bEntries)
  {
    SubmitEntries(state);
  }

  // Only reuse totals available when the existing detailed recorder is on.
  // Its per-connection baseline handles reconnects and counter resets.
  static const bool bTransport = plCommandLineUtils::GetGlobalInstance()->GetBoolOption("-Profiler.Transport", false);
  if (bTransport)
  {
    static thread_local plFrameMetricBinding transport;
    if (const auto handle = transport.Resolve(RegisterTransport))
    {
      plUInt64 totals[] = {0, 0, 0, state.m_Pending.m_uiBudgetSkips};
      for (const auto& connection : state.m_Pending.m_Connections)
      {
        totals[0] += connection.m_uiWireBytesSent;
        totals[1] += connection.m_uiWireBytesReceived;
        totals[2] += connection.m_uiPacketsLost;
      }

      plFrameMetrics::Add(handle, 0, totals);
    }
  }
#endif

  state.m_Capture.AddSample(std::move(state.m_Pending));
  state.m_Pending = plNetworkProfileSample();
  state.m_PendingEntry.Clear();
}

void plNetworkProfiler::RemovePeer(const plNetworkPeer* pPeer)
{
  plUniquePtr<PeerState> state;
  {
    PL_LOCK(s_Mutex);
    plUniquePtr<PeerState>* pState = nullptr;
    if (!s_Peers.TryGetValue(pPeer, pState))
      return;

    state = std::move(*pState);
    s_Peers.Remove(pPeer);
  }

  const plString& sFile = CaptureFile();
  if (sFile.IsEmpty() || state->m_Capture.m_Samples.IsEmpty())
    return;

  if (state->m_Capture.SaveFiles(sFile).Succeeded())
    plLog::Info("Networking: wrote {} s of traffic to '{}' and its summary next to it.", plArgF(state->m_Capture.GetDuration(), 1), sFile);
  else
    plLog::Error("Networking: the traffic capture '{}' cannot be written.", sFile);
}

void plNetworkProfiler::ReadCapture(const plNetworkPeer* pPeer, const plDelegate<void(const plNetworkProfileCapture&)>& func)
{
  PL_LOCK(s_Mutex);
  plUniquePtr<PeerState>* pState = nullptr;
  if (s_Peers.TryGetValue(pPeer, pState))
    func((*pState)->m_Capture);
}

void plNetworkProfiler::GetLiveSummaryJson(const plNetworkPeer* pPeer, plStringBuilder& out_sJson)
{
  out_sJson.Clear();

  PL_LOCK(s_Mutex);
  plUniquePtr<PeerState>* pState = nullptr;
  if (!s_Peers.TryGetValue(pPeer, pState))
    return;

  const plNetworkProfileCapture& capture = (*pState)->m_Capture;

  plHybridArray<plUInt32, 64> sent, received;
  capture.GetBytesPerSecond(sent, received);

  const plNetworkProfileCapture::Totals totals = capture.GetTotals();
  const plUInt64 uiWire = totals.m_uiWireBytesSent + totals.m_uiWireBytesReceived;
  const plUInt64 uiPayload = totals.m_uiBytesSent + totals.m_uiBytesReceived;

  out_sJson.Append("{\"sentBps\":[");
  for (plUInt32 i = 0; i < sent.GetCount(); ++i)
    out_sJson.AppendFormat(i == 0 ? "{}" : ",{}", sent[i]);
  out_sJson.Append("],\"receivedBps\":[");
  for (plUInt32 i = 0; i < received.GetCount(); ++i)
    out_sJson.AppendFormat(i == 0 ? "{}" : ",{}", received[i]);
  out_sJson.AppendFormat("],\"overheadShare\":{},\"budgetSkips\":{},\"packetsLost\":{},\"topSent\":",
    plArgF(uiWire > uiPayload ? static_cast<double>(uiWire - uiPayload) / static_cast<double>(uiWire) : 0.0, 3), totals.m_uiBudgetSkips, totals.m_uiPacketsLost);

  // bytes per second over the last five seconds
  constexpr double fRecent = 5.0;
  AppendTopEntries(out_sJson, capture, fRecent, false, 5, fRecent, "bps");
  out_sJson.Append(",\"topReceived\":");
  AppendTopEntries(out_sJson, capture, fRecent, true, 5, fRecent, "bps");
  out_sJson.Append("}");
}

plResult plNetworkProfiler::SaveCapture(const plNetworkPeer* pPeer, plStringView sFile)
{
  PL_LOCK(s_Mutex);
  plUniquePtr<PeerState>* pState = nullptr;
  if (!s_Peers.TryGetValue(pPeer, pState))
    return PL_FAILURE;

  return (*pState)->m_Capture.SaveFiles(sFile);
}

void plNetworkProfiler::Reset(const plNetworkPeer* pPeer)
{
  PL_LOCK(s_Mutex);
  plUniquePtr<PeerState>* pState = nullptr;
  if (!s_Peers.TryGetValue(pPeer, pState))
    return;

  (*pState)->m_Capture.Clear();
  (*pState)->m_uiPrivateSerial = 0;
  (*pState)->m_Pending = plNetworkProfileSample();
  (*pState)->m_PendingEntry.Clear();
  (*pState)->m_Start = plTime::Now();
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Core_Implementation_NetworkProfiler);
