#include <NetworkPlugin/NetworkPluginPCH.h>

#include <Foundation/Containers/Map.h>
#include <Foundation/Containers/Set.h>
#include <Foundation/Profiling/FrameMetrics.h>
#include <Foundation/Profiling/Profiling.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <NetworkPlugin/Core/NetworkProfileAnalysis.h>

static plUInt64 RegisterRankedFindings()
{
  using Unit = plFrameMetrics::Unit;
  using View = plFrameMetrics::View;
  static const char* const rows[] = {
    "01", "02", "03", "04", "05", "06", "07", "08",
    "09", "10", "11", "12", "13", "14", "15", "16"};
  static const plFrameMetrics::Column columns[] = {
    {"Info 1 Warn 2 Problem 3", Unit::Count, View::Heatmap},
    {"plasma.networking.evidence", Unit::Count, View::RowLink},
    {"Range start", Unit::Milliseconds, View::Interval},
    {"Duration", Unit::Milliseconds, View::Chart}};
  return plFrameMetrics::Register("plasma.networking.findings", 3, "Ranked findings", "Rank", rows, columns, false);
}

namespace
{
  using Analysis = plNetworkProfileAnalysis;

  static plUInt64 RegisterEvidence()
  {
    using Unit = plFrameMetrics::Unit;
    using View = plFrameMetrics::View;
    static const char* const rows[] = {
      "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P"};
    static const plFrameMetrics::Column columns[] = {
      {"Table code", Unit::Count, View::Heatmap},
      {"Sent bytes per second", Unit::Bytes, View::Chart},
      {"Received bytes per second", Unit::Bytes, View::Chart},
      {"Messages per second", Unit::Count, View::Chart}};
    return plFrameMetrics::Register("plasma.networking.evidence", 1, "Finding evidence", "Subject", rows, columns, false);
  }

  struct EvidenceKey
  {
    Analysis::Table m_Table = Analysis::Table::None;
    plString m_Key;
    plUInt64 m_uiSource = 0;
  };

  // Bound the lookup cost independently of the size of the original analysis.
  // Keys stay on this thread. A missing or ambiguous lookup cannot jump to another subject.
  static bool ResolveEvidence(const Analysis& analysis, const Analysis::Finding& finding, float* out_values)
  {
    using Table = Analysis::Table;
    const auto store = [&](double sent, double received, double messages)
    {
      out_values[0] = static_cast<float>(finding.m_Table);
      out_values[1] = static_cast<float>(sent);
      out_values[2] = static_cast<float>(received);
      out_values[3] = static_cast<float>(messages);
    };
    if (finding.m_Table == Table::Categories && finding.m_sRowKey.IsEmpty())
    {
      const auto& summary = analysis.m_Summary;
      store(summary.m_fSentPerSecond, summary.m_fReceivedPerSecond, summary.m_fMessagesPerSecond);
      return true;
    }
    if (finding.m_Table == Table::Connections)
    {
      for (plUInt32 i = 0; i < analysis.m_Connections.GetCount() && i < 64; ++i)
      {
        const auto& connection = analysis.m_Connections[i];
        if (connection.GetName() == finding.m_sRowKey)
        {
          store(connection.m_fSentPerSecond, connection.m_fReceivedPerSecond, connection.m_fMessagesSentPerSecond);
          return true;
        }
      }
      return false;
    }

    const plDynamicArray<Analysis::Row>* rows = nullptr;
    switch (finding.m_Table)
    {
      case Table::Objects:
        rows = &analysis.m_Objects;
        break;
      case Table::Components:
        rows = &analysis.m_Components;
        break;
      case Table::Rpcs:
        rows = &analysis.m_Rpcs;
        break;
      default:
        return false;
    }
    if (rows->GetCount() > 64)
    {
      return false;
    }
    const Analysis::Row* match = nullptr;
    for (const auto& row : *rows)
    {
      if (row.m_sName.GetElementCount() <= 128 && row.m_sObject.GetElementCount() <= 128 && row.GetKey() == finding.m_sRowKey)
      {
        if (match)
        {
          return false;
        }
        match = &row;
      }
    }
    if (!match)
    {
      return false;
    }
    store(match->m_fSentPerSecond, match->m_fReceivedPerSecond, match->m_fMessagesPerSecond);
    return true;
  }
} // namespace

bool plNetworkFindingPublisher::Publish(const plNetworkProfileAnalysis& analysis)
{
  const auto* options = plCommandLineUtils::GetGlobalInstance();
  if (!options->GetBoolOption("-Profiler.Findings", false))
  {
    return false;
  }

  // Editor and game sessions are in separate processes. Only an explicit port
  // may start a listener here. Do not retry a failed bind on every panel tick.
  if (!plProfilingSystem::IsActive() && !m_bAttempted)
  {
    m_bAttempted = true;
    const auto port = options->GetIntOption("-Profiler.FindingsPort", 0);
    if (port < 1024 || port > 65526)
    {
      return false;
    }

    plProfilingSystem::SessionDesc desc;
    desc.m_sAppName = "Network analysis";
    desc.m_uiListenPort = static_cast<plUInt16>(port);
    if (plProfilingSystem::StartSession(desc).Failed())
    {
      return false;
    }
    m_uiOwnedGeneration = plFrameMetrics::Generation();
    if (!m_uiOwnedGeneration)
    {
      plProfilingSystem::StopSession();
      return false;
    }
  }

  if (!plFrameMetrics::Generation())
  {
    return false;
  }
  if (!m_uiSource)
  {
    static plUInt64 uiNextSource = 0;
    m_uiSource = ++uiNextSource;
  }
  const bool findings = analysis.PublishFindings(m_uiSource);
  if (options->GetBoolOption("-Profiler.Windows", false))
  {
    return analysis.PublishWindow() && findings;
  }
  return findings;
}

bool plNetworkProfileAnalysis::PublishWindow() const
{
  using Unit = plFrameMetrics::Unit;
  using View = plFrameMetrics::View;
  static thread_local plFrameMetricBinding categories;
  const auto table = categories.Resolve(
    []() -> plUInt64
    {
      static const char* const rows[] = {
        "Protocol", "Time", "Level", "Spawn", "Replication", "Transform", "Prediction", "RPC", "Game", "Other"};
      static_assert(PL_ARRAY_SIZE(rows) == plNetworkTrafficCategory::Count);
      static const plFrameMetrics::Column columns[] = {{"Sent bytes per second", Unit::Bytes, View::Chart},
        {"Received bytes per second", Unit::Bytes, View::Chart}, {"Messages per second", Unit::Count, View::Heatmap},
        {"Mean message bytes", Unit::Bytes, View::Chart}};
      return plFrameMetrics::Register("plasma.networking.window.categories", 1, "Window rates", "Category", rows, columns, false);
    });

  static thread_local plFrameMetricBinding window;
  const auto bounds = window.Resolve(
    []() -> plUInt64
    {
      static const char* const rows[] = {"Selection"};
      static const plFrameMetrics::Column columns[] = {{"Source start", Unit::Milliseconds, View::Interval},
        {"Source span", Unit::Milliseconds, View::Chart}, {"Rate denominator", Unit::Milliseconds, View::Chart},
        {"Max RTT", Unit::Milliseconds, View::Chart}};
      return plFrameMetrics::Register("plasma.networking.window", 1, "Analysis window", "Range", rows, columns, false);
    });
  if (!table || !bounds || m_Categories.GetCount() > plNetworkTrafficCategory::Count)
  {
    return false;
  }

  // The analyzer sorts by share. Use the fixed category ordinal so rank changes
  // and categories absent from the next selection cannot move or retain data.
  float rates[4 * plNetworkTrafficCategory::Count] = {};
  for (const auto& row : m_Categories)
  {
    const auto category = static_cast<plUInt32>(row.m_Category);
    if (category >= plNetworkTrafficCategory::Count)
    {
      return false;
    }
    float* cells = rates + 4 * category;
    cells[0] = static_cast<float>(row.m_fSentPerSecond);
    cells[1] = static_cast<float>(row.m_fReceivedPerSecond);
    cells[2] = static_cast<float>(row.m_fMessagesPerSecond);
    cells[3] = static_cast<float>(row.m_fAverageSize);
  }

  const float times[] = {
    static_cast<float>(m_fFrom * 1000.0),
    static_cast<float>(plMath::Max(0.0, m_fTo - m_fFrom) * 1000.0),
    static_cast<float>(m_Summary.m_fDuration * 1000.0),
    m_Summary.m_fMaxRttMs};
  return plFrameMetrics::Snapshot(bounds, times) && plFrameMetrics::Snapshot(table, rates);
}

void plNetworkFindingPublisher::Reset()
{
  if (m_uiOwnedGeneration && m_uiOwnedGeneration == plFrameMetrics::Generation())
  {
    plProfilingSystem::StopSession();
  }
  m_uiOwnedGeneration = 0;
  m_uiSource = 0;
  m_bAttempted = false;
}

bool plNetworkProfileAnalysis::PublishFindings(plUInt64 uiSource) const
{
  static thread_local plFrameMetricBinding binding;
  const auto handle = binding.Resolve(RegisterRankedFindings);
  if (!handle)
  {
    return false;
  }

  static thread_local plFrameMetricBinding evidenceBinding;
  static thread_local EvidenceKey subjects[16];
  static thread_local plUInt64 previous = 0;
  static thread_local plUInt32 used = 0;
  const auto target = evidenceBinding.Resolve(RegisterEvidence);
  if (target != previous)
  {
    previous = target;
    used = 0;
  }

  // Never forward titles, details or row keys. A zero duration means no time link.
  float values[16 * 4] = {};
  float evidence[16 * 4] = {};
  const auto count = plMath::Min<plUInt32>(16, m_Findings.GetCount());
  for (plUInt32 i = 0; i < count; ++i)
  {
    const auto& finding = m_Findings[i];
    values[4 * i] = static_cast<float>(3 - finding.m_Severity);
    if (target && finding.m_sRowKey.GetElementCount() <= 128)
    {
      plUInt32 index = 0;
      while (index < used && (subjects[index].m_uiSource != uiSource || subjects[index].m_Table != finding.m_Table ||
                               subjects[index].m_Key != finding.m_sRowKey))
      {
        ++index;
      }
      if (index < PL_ARRAY_SIZE(subjects) && ResolveEvidence(*this, finding, evidence + 4 * index))
      {
        if (index == used)
        {
          subjects[used++] = {finding.m_Table, finding.m_sRowKey, uiSource};
        }
        values[4 * i + 1] = static_cast<float>(index + 1);
      }
    }
    if (finding.m_fFrom >= 0 && finding.m_fTo > finding.m_fFrom)
    {
      values[4 * i + 2] = static_cast<float>(finding.m_fFrom * 1000.0);
      values[4 * i + 3] = static_cast<float>((finding.m_fTo - finding.m_fFrom) * 1000.0);
    }
  }

  if (target && !plFrameMetrics::Snapshot(target, evidence))
  {
    return false;
  }
  return plFrameMetrics::Snapshot(handle, values);
}

namespace
{
  struct EntryTotal
  {
    plUInt64 m_uiSent = 0;
    plUInt64 m_uiReceived = 0;
    plUInt64 m_uiMessages = 0;
  };

  struct ConnectionTotal
  {
    plUInt64 m_uiSent = 0;
    plUInt64 m_uiReceived = 0;
    plUInt64 m_uiWire = 0;
    plUInt64 m_uiPayload = 0;
    plUInt64 m_uiMessagesSent = 0;
    plUInt64 m_uiLost = 0;
    plDynamicArray<float> m_Rtts;
    plDynamicArray<double> m_RttTimes;
  };

  /// Adds an entry's totals to the row for sKey, made from the entry the first time.
  void AddToRow(plMap<plString, plUInt32>& inout_index, plDynamicArray<plNetworkProfileAnalysis::Row>& inout_rows, plDynamicArray<plSet<plString>>& inout_objects,
    const plString& sKey, const plNetworkProfileEntry& entry, const EntryTotal& total, bool bKeepObject, plStringView sName)
  {
    bool bExisted = false;
    auto it = inout_index.FindOrAdd(sKey, &bExisted);
    if (!bExisted)
    {
      it.Value() = inout_rows.GetCount();
      plNetworkProfileAnalysis::Row& row = inout_rows.ExpandAndGetRef();
      row.m_Category = entry.m_Category;
      row.m_sName = sName;
      if (bKeepObject)
        row.m_sObject = entry.m_sObject;
      inout_objects.ExpandAndGetRef();
    }

    plNetworkProfileAnalysis::Row& row = inout_rows[it.Value()];
    row.m_fSentPerSecond += static_cast<double>(total.m_uiSent);
    row.m_fReceivedPerSecond += static_cast<double>(total.m_uiReceived);
    row.m_fMessagesPerSecond += static_cast<double>(total.m_uiMessages);

    if (!entry.m_sObject.IsEmpty())
      inout_objects[it.Value()].Insert(entry.m_sObject);
  }

  /// Turns byte and message totals into rates and shares.
  void FinishRows(plDynamicArray<plNetworkProfileAnalysis::Row>& inout_rows, const plDynamicArray<plSet<plString>>& objects, double fDuration, double fTraffic)
  {
    for (plUInt32 i = 0; i < inout_rows.GetCount(); ++i)
    {
      plNetworkProfileAnalysis::Row& row = inout_rows[i];
      const double fBytes = row.m_fSentPerSecond + row.m_fReceivedPerSecond;
      row.m_fAverageSize = row.m_fMessagesPerSecond > 0.0 ? fBytes / row.m_fMessagesPerSecond : 0.0;
      row.m_fShare = fTraffic > 0.0 ? fBytes / fTraffic : 0.0;
      row.m_fSentPerSecond /= fDuration;
      row.m_fReceivedPerSecond /= fDuration;
      row.m_fMessagesPerSecond /= fDuration;
      row.m_uiObjects = objects[i].GetCount();
    }

    inout_rows.Sort([](const plNetworkProfileAnalysis::Row& a, const plNetworkProfileAnalysis::Row& b)
      { return a.m_fShare > b.m_fShare; });
  }

  plString Describe(const plNetworkProfileAnalysis::Row& row)
  {
    plStringBuilder s;
    if (row.m_sObject.IsEmpty())
      s = row.m_sName;
    else
      s.SetFormat("{} on {}", row.m_sName, row.m_sObject);
    return s;
  }
} // namespace

plString plNetworkProfileAnalysis::Row::GetKey() const
{
  plStringBuilder sKey;
  sKey.SetFormat("{}|{}|{}", plNetworkTrafficCategory::GetName(m_Category), m_sName, m_sObject);
  return sKey;
}

plString plNetworkProfileAnalysis::GetConnectionName(plUInt32 uiConnection)
{
  if (uiConnection == plNetworkProfileConnectionSample::ServerConnection)
    return "Server";

  plStringBuilder s;
  s.SetFormat("Connection {}", uiConnection);
  return s;
}

plString plNetworkProfileAnalysis::FormatTime(double fSeconds)
{
  const plInt64 iSeconds = static_cast<plInt64>(plMath::Floor(plMath::Max(fSeconds, 0.0)));
  plStringBuilder s;
  s.SetFormat("{}:{}", iSeconds / 60, plArgI(iSeconds % 60, 2, true));
  return s;
}

plString plNetworkProfileAnalysis::FormatRate(double fBytesPerSecond)
{
  plStringBuilder s;
  if (fBytesPerSecond >= 1024.0 * 1024.0)
    s.SetFormat("{} MB/s", plArgF(fBytesPerSecond / (1024.0 * 1024.0), 2));
  else if (fBytesPerSecond >= 1024.0)
    s.SetFormat("{} kB/s", plArgF(fBytesPerSecond / 1024.0, 1));
  else
    s.SetFormat("{} B/s", plArgF(fBytesPerSecond, 0));
  return s;
}

plString plNetworkProfileAnalysis::FormatSize(double fBytes)
{
  plStringBuilder s;
  if (fBytes >= 1024.0)
    s.SetFormat("{} kB", plArgF(fBytes / 1024.0, 1));
  else
    s.SetFormat("{} B", plArgF(fBytes, 0));
  return s;
}

void plNetworkProfileAnalysis::BuildTimeline(const plNetworkProfileCapture& capture)
{
  m_Seconds.Clear();
  if (capture.m_Samples.IsEmpty())
    return;

  // whole seconds; the one still running at the end is left out unless it is the only one
  const plInt64 iFirst = static_cast<plInt64>(plMath::Floor(capture.m_Samples.PeekFront().m_fTime));
  plInt64 iEnd = static_cast<plInt64>(plMath::Floor(capture.m_Samples.PeekBack().m_fTime));
  if (iEnd <= iFirst)
    iEnd = iFirst + 1;

  m_Seconds.SetCount(static_cast<plUInt32>(iEnd - iFirst));
  for (plUInt32 i = 0; i < m_Seconds.GetCount(); ++i)
    m_Seconds[i].m_fStart = static_cast<double>(iFirst + i);

  for (const plNetworkProfileSample& sample : capture.m_Samples)
  {
    const plInt64 iSecond = static_cast<plInt64>(plMath::Floor(sample.m_fTime));
    if (iSecond < iFirst || iSecond >= iEnd)
      continue;

    Second& second = m_Seconds[static_cast<plUInt32>(iSecond - iFirst)];
    second.m_uiBudgetSkips += sample.m_uiBudgetSkips;

    for (const plNetworkProfileEntrySample& entrySample : sample.m_Entries)
    {
      const plNetworkTrafficCategory::Enum category = capture.m_Entries[entrySample.m_uiEntry].m_Category;
      (entrySample.m_bReceived ? second.m_Received : second.m_Sent)[category] += entrySample.m_uiBytes;
    }

    for (const plNetworkProfileConnectionSample& connection : sample.m_Connections)
    {
      second.m_uiBytesSent += connection.m_uiBytesSent;
      second.m_uiBytesReceived += connection.m_uiBytesReceived;
      second.m_uiPacketsLost += connection.m_uiPacketsLost;
      second.m_fMaxRttMs = plMath::Max(second.m_fMaxRttMs, connection.m_fRttMs);
    }
  }
}

void plNetworkProfileAnalysis::Analyze(const plNetworkProfileCapture& capture, double fFrom, double fTo)
{
  m_Summary = Summary();
  m_Objects.Clear();
  m_Components.Clear();
  m_Rpcs.Clear();
  m_Categories.Clear();
  m_Connections.Clear();
  m_Findings.Clear();

  BuildTimeline(capture);

  if (capture.m_Samples.IsEmpty())
  {
    m_fCaptureStart = m_fCaptureEnd = m_fFrom = m_fTo = 0.0;
    return;
  }

  m_fCaptureStart = capture.m_Samples.PeekFront().m_fTime;
  m_fCaptureEnd = capture.m_Samples.PeekBack().m_fTime;

  const bool bAll = fTo <= fFrom;
  m_fFrom = bAll ? m_fCaptureStart : plMath::Max(fFrom, m_fCaptureStart);
  m_fTo = bAll ? m_fCaptureEnd : plMath::Min(fTo, m_fCaptureEnd);

  // the range's samples: the ticks in [from, to), or all of them
  plDynamicArray<EntryTotal> entries;
  entries.SetCount(capture.m_Entries.GetCount());
  plMap<plUInt32, ConnectionTotal> connections;
  double fFirst = -1.0, fLast = -1.0;

  for (const plNetworkProfileSample& sample : capture.m_Samples)
  {
    if (!bAll && (sample.m_fTime < fFrom || sample.m_fTime >= fTo))
      continue;

    if (fFirst < 0.0)
      fFirst = sample.m_fTime;
    fLast = sample.m_fTime;

    m_Summary.m_uiBudgetSkips += sample.m_uiBudgetSkips;

    for (const plNetworkProfileEntrySample& entrySample : sample.m_Entries)
    {
      EntryTotal& total = entries[entrySample.m_uiEntry];
      (entrySample.m_bReceived ? total.m_uiReceived : total.m_uiSent) += entrySample.m_uiBytes;
      total.m_uiMessages += entrySample.m_uiMessages;
    }

    for (const plNetworkProfileConnectionSample& connectionSample : sample.m_Connections)
    {
      ConnectionTotal& total = connections[connectionSample.m_uiConnection];
      total.m_uiSent += connectionSample.m_uiBytesSent;
      total.m_uiReceived += connectionSample.m_uiBytesReceived;
      total.m_uiWire += static_cast<plUInt64>(connectionSample.m_uiWireBytesSent) + connectionSample.m_uiWireBytesReceived;
      total.m_uiPayload += static_cast<plUInt64>(connectionSample.m_uiBytesSent) + connectionSample.m_uiBytesReceived;
      total.m_uiMessagesSent += connectionSample.m_uiMessagesSent;
      total.m_uiLost += connectionSample.m_uiPacketsLost;
      if (connectionSample.m_fRttMs > 0.0f)
      {
        total.m_Rtts.PushBack(connectionSample.m_fRttMs);
        total.m_RttTimes.PushBack(sample.m_fTime);
      }
    }
  }

  if (fFirst < 0.0)
    return;

  // a range of one tick still counts as one tick's worth of time
  const double fTickGuess = capture.m_Samples.GetCount() > 1 ? capture.GetDuration() / static_cast<double>(capture.m_Samples.GetCount() - 1) : 1.0 / 60.0;
  const double fDuration = plMath::Max(fLast - fFirst + fTickGuess, 0.001);
  m_Summary.m_fDuration = fDuration;

  // the tables
  {
    plUInt64 uiTraffic = 0;
    for (const EntryTotal& total : entries)
      uiTraffic += total.m_uiSent + total.m_uiReceived;
    const double fTraffic = static_cast<double>(uiTraffic);

    plMap<plString, plUInt32> objectIndex, typeIndex, rpcIndex, categoryIndex;
    plDynamicArray<plSet<plString>> objectSets, typeSets, rpcSets, categorySets;

    for (plUInt32 i = 0; i < entries.GetCount(); ++i)
    {
      const EntryTotal& total = entries[i];
      if (total.m_uiSent + total.m_uiReceived == 0)
        continue;

      const plNetworkProfileEntry& entry = capture.m_Entries[i];
      const plStringView sCategory = plNetworkTrafficCategory::GetName(entry.m_Category);

      plStringBuilder sKey;
      sKey.SetFormat("{}|{}|{}", sCategory, entry.m_sName, entry.m_sObject);
      if (entry.m_Category == plNetworkTrafficCategory::Rpc)
      {
        AddToRow(rpcIndex, m_Rpcs, rpcSets, sKey, entry, total, true, entry.m_sName);
      }
      else
      {
        AddToRow(objectIndex, m_Objects, objectSets, sKey, entry, total, true, entry.m_sName);

        sKey.SetFormat("{}|{}|", sCategory, entry.m_sName);
        AddToRow(typeIndex, m_Components, typeSets, sKey, entry, total, false, entry.m_sName);
      }

      sKey.SetFormat("{}||", sCategory);
      AddToRow(categoryIndex, m_Categories, categorySets, sKey, entry, total, false, sCategory);
    }

    FinishRows(m_Objects, objectSets, fDuration, fTraffic);
    FinishRows(m_Components, typeSets, fDuration, fTraffic);
    FinishRows(m_Rpcs, rpcSets, fDuration, fTraffic);
    FinishRows(m_Categories, categorySets, fDuration, fTraffic);
  }

  // the connections
  {
    plUInt64 uiSent = 0, uiReceived = 0, uiWire = 0, uiPayload = 0;
    float fRttSum = 0.0f;
    plUInt32 uiRttConnections = 0;

    for (auto it : connections)
    {
      ConnectionTotal& total = it.Value();
      Connection& connection = m_Connections.ExpandAndGetRef();
      connection.m_uiConnection = it.Key();
      connection.m_fSentPerSecond = static_cast<double>(total.m_uiSent) / fDuration;
      connection.m_fReceivedPerSecond = static_cast<double>(total.m_uiReceived) / fDuration;
      connection.m_fMessagesSentPerSecond = static_cast<double>(total.m_uiMessagesSent) / fDuration;
      connection.m_fOverheadShare = total.m_uiWire > total.m_uiPayload ? static_cast<double>(total.m_uiWire - total.m_uiPayload) / static_cast<double>(total.m_uiWire) : 0.0;
      connection.m_uiPacketsLost = total.m_uiLost;
      connection.m_fLossShare = total.m_uiLost > 0 ? static_cast<double>(total.m_uiLost) / static_cast<double>(total.m_uiLost + plMath::Max<plUInt64>(total.m_uiMessagesSent, 1)) : 0.0;

      if (!total.m_Rtts.IsEmpty())
      {
        float fSum = 0.0f, fChange = 0.0f;
        for (plUInt32 i = 0; i < total.m_Rtts.GetCount(); ++i)
        {
          fSum += total.m_Rtts[i];
          if (i > 0)
            fChange += plMath::Abs(total.m_Rtts[i] - total.m_Rtts[i - 1]);

          if (total.m_Rtts[i] > connection.m_fMaxRttMs)
          {
            connection.m_fMaxRttMs = total.m_Rtts[i];
            connection.m_fMaxRttTime = total.m_RttTimes[i];
          }
        }

        connection.m_fAverageRttMs = fSum / static_cast<float>(total.m_Rtts.GetCount());
        connection.m_fJitterMs = total.m_Rtts.GetCount() > 1 ? fChange / static_cast<float>(total.m_Rtts.GetCount() - 1) : 0.0f;

        plDynamicArray<float> sorted = total.m_Rtts;
        sorted.Sort();
        connection.m_fMedianRttMs = sorted[sorted.GetCount() / 2];

        fRttSum += connection.m_fAverageRttMs;
        ++uiRttConnections;
      }

      uiSent += total.m_uiSent;
      uiReceived += total.m_uiReceived;
      uiWire += total.m_uiWire;
      uiPayload += total.m_uiPayload;

      m_Summary.m_uiPacketsLost += total.m_uiLost;
      m_Summary.m_fMaxRttMs = plMath::Max(m_Summary.m_fMaxRttMs, connection.m_fMaxRttMs);
      m_Summary.m_fWorstLossShare = plMath::Max(m_Summary.m_fWorstLossShare, connection.m_fLossShare);
    }

    m_Connections.Sort([](const Connection& a, const Connection& b)
      { return a.m_fMaxRttMs > b.m_fMaxRttMs; });

    m_Summary.m_fSentPerSecond = static_cast<double>(uiSent) / fDuration;
    m_Summary.m_fReceivedPerSecond = static_cast<double>(uiReceived) / fDuration;
    m_Summary.m_fOverheadShare = uiWire > uiPayload ? static_cast<double>(uiWire - uiPayload) / static_cast<double>(uiWire) : 0.0;
    m_Summary.m_fAverageRttMs = uiRttConnections > 0 ? fRttSum / static_cast<float>(uiRttConnections) : 0.0f;

    // messages both ways, from the entries: the connections count only what was sent
    plUInt64 uiAllMessages = 0, uiAllBytes = 0;
    for (const EntryTotal& total : entries)
    {
      uiAllMessages += total.m_uiMessages;
      uiAllBytes += total.m_uiSent + total.m_uiReceived;
    }
    m_Summary.m_fMessagesPerSecond = static_cast<double>(uiAllMessages) / fDuration;
    m_Summary.m_fAverageMessageSize = uiAllMessages > 0 ? static_cast<double>(uiAllBytes) / static_cast<double>(uiAllMessages) : 0.0;
  }

  BuildFindings(capture);
}

void plNetworkProfileAnalysis::BuildFindings(const plNetworkProfileCapture& capture)
{
  const double fTraffic = m_Summary.m_fSentPerSecond + m_Summary.m_fReceivedPerSecond;
  plStringBuilder sTitle, sDetail;

  auto add = [&](plNetworkFindingSeverity::Enum severity, Table table, plStringView sKey, double fWeight, double fFrom = -1.0, double fTo = -1.0)
  {
    Finding& finding = m_Findings.ExpandAndGetRef();
    finding.m_Severity = severity;
    finding.m_sTitle = sTitle;
    finding.m_sDetail = sDetail;
    finding.m_Table = table;
    finding.m_sRowKey = sKey;
    finding.m_fWeight = fWeight;
    finding.m_fFrom = fFrom;
    finding.m_fTo = fTo;
  };

  // one object takes a large share; only when there are others to compare it with
  if (fTraffic >= MinBytesPerSecond && m_Objects.GetCount() > 1)
  {
    for (const Row& row : m_Objects)
    {
      if (row.m_sObject.IsEmpty() || row.m_fShare < ObjectShare)
        continue;

      sTitle.SetFormat("{} is {}% of the traffic", Describe(row), plArgF(row.m_fShare * 100.0, 0));
      sDetail.SetFormat("{} sent, {} received, {} messages a second. Send it less often, or send less of it.", FormatRate(row.m_fSentPerSecond),
        FormatRate(row.m_fReceivedPerSecond), plArgF(row.m_fMessagesPerSecond, 1));
      add(plNetworkFindingSeverity::Warning, Table::Objects, row.GetKey(), row.m_fShare);
    }
  }

  // one component type takes a large share over several objects
  if (fTraffic >= MinBytesPerSecond && m_Components.GetCount() > 1)
  {
    for (const Row& row : m_Components)
    {
      if (row.m_uiObjects < 2 || row.m_fShare < TypeShare)
        continue;

      sTitle.SetFormat("{} on {} objects is {}% of the traffic", row.m_sName, row.m_uiObjects, plArgF(row.m_fShare * 100.0, 0));
      sDetail.SetFormat("{} per object. A change to how often or how precisely this type sends pays off on every one of them.",
        FormatRate((row.m_fSentPerSecond + row.m_fReceivedPerSecond) / static_cast<double>(row.m_uiObjects)));
      add(plNetworkFindingSeverity::Warning, Table::Components, row.GetKey(), row.m_fShare);
    }
  }

  // the bandwidth budget held updates back
  if (m_Summary.m_uiBudgetSkips > 0)
  {
    double fFirst = -1.0, fLast = -1.0;
    for (const Second& second : m_Seconds)
    {
      if (second.m_uiBudgetSkips == 0 || second.m_fStart + 1.0 <= m_fFrom || second.m_fStart > m_fTo)
        continue;
      if (fFirst < 0.0)
        fFirst = second.m_fStart;
      fLast = second.m_fStart + 1.0;
    }
    if (fFirst < 0.0)
    {
      fFirst = m_fFrom;
      fLast = m_fTo;
    }

    // what went out most while it held back: the entries of those seconds
    plDynamicArray<plUInt64> sent;
    sent.SetCount(capture.m_Entries.GetCount());
    for (const plNetworkProfileSample& sample : capture.m_Samples)
    {
      if (sample.m_fTime < fFirst || sample.m_fTime >= fLast)
        continue;
      for (const plNetworkProfileEntrySample& entrySample : sample.m_Entries)
      {
        if (!entrySample.m_bReceived)
          sent[entrySample.m_uiEntry] += entrySample.m_uiBytes;
      }
    }

    plHybridArray<plUInt32, 3> top;
    for (plUInt32 i = 0; i < sent.GetCount(); ++i)
    {
      if (sent[i] == 0)
        continue;
      top.PushBack(i);
      top.Sort([&](plUInt32 a, plUInt32 b)
        { return sent[a] > sent[b]; });
      if (top.GetCount() > 3)
        top.PopBack();
    }

    plStringBuilder sTop;
    for (plUInt32 i = 0; i < top.GetCount(); ++i)
    {
      const plNetworkProfileEntry& entry = capture.m_Entries[top[i]];
      if (i > 0)
        sTop.Append(i + 1 == top.GetCount() ? " and " : ", ");
      if (entry.m_sObject.IsEmpty())
        sTop.Append(entry.m_sName);
      else
        sTop.AppendFormat("{} on {}", entry.m_sName, entry.m_sObject);
    }

    sTitle.SetFormat("The bandwidth budget held back {} updates", m_Summary.m_uiBudgetSkips);
    if (sTop.IsEmpty())
      sDetail.SetFormat("Between {} and {}. Raise the budget, or lower how often the busiest objects send.", FormatTime(fFirst), FormatTime(fLast));
    else
      sDetail.SetFormat("Between {} and {}; most of what went out then was {}. Raise the budget, or lower how often these send.", FormatTime(fFirst), FormatTime(fLast), sTop);

    // Show selects the busiest of them
    plString sKey;
    Table table = Table::Objects;
    if (!top.IsEmpty())
    {
      const plNetworkProfileEntry& entry = capture.m_Entries[top[0]];
      plStringBuilder s;
      s.SetFormat("{}|{}|{}", plNetworkTrafficCategory::GetName(entry.m_Category), entry.m_sName, entry.m_sObject);
      sKey = s;
      if (entry.m_Category == plNetworkTrafficCategory::Rpc)
        table = Table::Rpcs;
    }
    add(plNetworkFindingSeverity::Problem, table, sKey, static_cast<double>(m_Summary.m_uiBudgetSkips), fFirst, fLast);
  }

  for (const Connection& connection : m_Connections)
  {
    // packet loss
    if (connection.m_fLossShare >= LossShare)
    {
      sTitle.SetFormat("{} lost {}% of its packets", connection.GetName(), plArgF(connection.m_fLossShare * 100.0, 1));
      sDetail.SetFormat("{} packets lost against {} messages a second sent.", connection.m_uiPacketsLost, plArgF(connection.m_fMessagesSentPerSecond, 1));
      add(plNetworkFindingSeverity::Problem, Table::Connections, connection.GetName(), connection.m_fLossShare * 100.0);
    }

    // a round-trip spike
    if (connection.m_fMaxRttMs >= RttSpikeMs && connection.m_fMaxRttMs >= 2.0f * connection.m_fMedianRttMs)
    {
      sTitle.SetFormat("The round trip of {} reached {} ms at {}", connection.GetName(), plArgF(connection.m_fMaxRttMs, 0), FormatTime(connection.m_fMaxRttTime));
      sDetail.SetFormat("Its median is {} ms.", plArgF(connection.m_fMedianRttMs, 0));
      add(plNetworkFindingSeverity::Warning, Table::Connections, connection.GetName(), connection.m_fMaxRttMs / 1000.0,
        plMath::Max(m_fCaptureStart, connection.m_fMaxRttTime - 2.0), plMath::Min(m_fCaptureEnd, connection.m_fMaxRttTime + 3.0));
    }
  }

  // chatty RPCs
  for (const Row& row : m_Rpcs)
  {
    if (row.m_fMessagesPerSecond < RpcCallsPerSecond)
      continue;

    sTitle.SetFormat("{} is called {} times a second", row.m_sName, plArgF(row.m_fMessagesPerSecond, 0));
    if (row.m_sObject.IsEmpty())
      sDetail = "Batch the calls, or replicate the state they carry instead.";
    else
      sDetail.SetFormat("On {}. Batch the calls, or replicate the state they carry instead.", row.m_sObject);
    add(plNetworkFindingSeverity::Warning, Table::Rpcs, row.GetKey(), row.m_fMessagesPerSecond / 100.0);
  }

  // the transport's overhead
  if (m_Summary.m_fOverheadShare >= OverheadShare)
  {
    sTitle.SetFormat("Transport overhead is {}%", plArgF(m_Summary.m_fOverheadShare * 100.0, 0));
    sDetail.SetFormat("Headers and acknowledgements outweigh the messages, which average {}. Fewer, larger messages cost less.", FormatSize(m_Summary.m_fAverageMessageSize));
    add(plNetworkFindingSeverity::Info, Table::Categories, {}, m_Summary.m_fOverheadShare);
  }

  m_Findings.Sort([](const Finding& a, const Finding& b)
    {
      if (a.m_Severity != b.m_Severity)
        return a.m_Severity < b.m_Severity;
      return a.m_fWeight > b.m_fWeight; });
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Core_Implementation_NetworkProfileAnalysis);
