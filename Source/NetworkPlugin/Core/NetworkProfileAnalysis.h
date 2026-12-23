#pragma once

#include <NetworkPlugin/Core/NetworkProfiler.h>

/// \brief How much a finding of plNetworkProfileAnalysis matters.
struct PL_NETWORKPLUGIN_DLL plNetworkFindingSeverity
{
  enum Enum : plUInt8
  {
    Problem, ///< traffic was lost or held back
    Warning, ///< something costs more than it should
    Info,
  };
};

/// \brief What a capture says about a range of its time: totals, a per-second timeline by category, the traffic of every
/// object, component type, RPC and category, every connection, and the findings that stand out.
///
/// The network profiler panel analyses the capture it shows with this whenever the capture or the selected range
/// changes. Rates are per second of the range. "Traffic" is message bytes both ways (what the game sent and received,
/// without the transport's headers); the transport's share is the overhead.
class PL_NETWORKPLUGIN_DLL plNetworkProfileAnalysis
{
public:
  /// \name Finding thresholds
  ///@{
  static constexpr double ObjectShare = 0.25;         ///< one object's share of the traffic
  static constexpr double TypeShare = 0.40;           ///< one component type's share, summed over its objects
  static constexpr double LossShare = 0.01;           ///< packets lost against the messages a connection sent
  static constexpr float RttSpikeMs = 150.0f;         ///< a round trip at least this long and twice the median
  static constexpr double RpcCallsPerSecond = 30.0;   ///< calls of one RPC on one object
  static constexpr double OverheadShare = 0.40;       ///< the transport's share of the wire bytes
  static constexpr double MinBytesPerSecond = 256.0;  ///< less traffic than this makes no share finding
  ///@}

  /// One whole second of the capture, for the timeline.
  struct Second
  {
    double m_fStart = 0.0; ///< capture time
    plUInt32 m_Sent[plNetworkTrafficCategory::Count] = {};
    plUInt32 m_Received[plNetworkTrafficCategory::Count] = {};
    plUInt32 m_uiBytesSent = 0;
    plUInt32 m_uiBytesReceived = 0;
    float m_fMaxRttMs = 0.0f;
    plUInt32 m_uiPacketsLost = 0;
    plUInt32 m_uiBudgetSkips = 0;
  };

  /// The table a row or finding belongs to.
  enum class Table : plUInt8
  {
    None,
    Objects,
    Components,
    Rpcs,
    Connections,
    Categories,
  };

  /// A row of the Objects, Components, RPCs or Categories table.
  struct PL_NETWORKPLUGIN_DLL Row
  {
    plNetworkTrafficCategory::Enum m_Category = plNetworkTrafficCategory::Other;
    plString m_sName;         ///< the component type, "Type.Function" or the message's name; the category's name in Categories
    plString m_sObject;       ///< the object; empty in Components and Categories and for messages without an object
    plUInt32 m_uiObjects = 0; ///< Components: the objects of the type
    double m_fSentPerSecond = 0.0;
    double m_fReceivedPerSecond = 0.0;
    double m_fMessagesPerSecond = 0.0; ///< both ways; calls for an RPC
    double m_fAverageSize = 0.0;       ///< bytes per message
    double m_fShare = 0.0;             ///< of the traffic, 0 to 1

    /// What a finding names to select the row.
    plString GetKey() const;
  };

  struct Connection
  {
    plUInt32 m_uiConnection = 0;
    double m_fSentPerSecond = 0.0;
    double m_fReceivedPerSecond = 0.0;
    double m_fMessagesSentPerSecond = 0.0;
    double m_fOverheadShare = 0.0;
    float m_fAverageRttMs = 0.0f;
    float m_fMedianRttMs = 0.0f;
    float m_fMaxRttMs = 0.0f;
    double m_fMaxRttTime = 0.0;   ///< capture time of the worst round trip
    float m_fJitterMs = 0.0f;     ///< mean change of the round trip from one tick to the next
    plUInt64 m_uiPacketsLost = 0;
    double m_fLossShare = 0.0;    ///< packets lost against the messages sent, 0 to 1

    plString GetName() const { return GetConnectionName(m_uiConnection); }
  };

  struct Finding
  {
    plNetworkFindingSeverity::Enum m_Severity = plNetworkFindingSeverity::Info;
    plString m_sTitle;
    plString m_sDetail;
    Table m_Table = Table::None; ///< where Show goes
    plString m_sRowKey;          ///< the row Show selects (Row::GetKey or the connection's name)
    double m_fFrom = -1.0;       ///< the capture time range Show selects; m_fTo <= m_fFrom for none
    double m_fTo = -1.0;
    double m_fWeight = 0.0;      ///< orders findings of one severity, largest first
  };

  struct Summary
  {
    double m_fDuration = 0.0; ///< seconds of the range that hold samples
    double m_fSentPerSecond = 0.0;
    double m_fReceivedPerSecond = 0.0;
    double m_fMessagesPerSecond = 0.0;
    double m_fAverageMessageSize = 0.0;
    double m_fOverheadShare = 0.0;
    float m_fAverageRttMs = 0.0f;
    float m_fMaxRttMs = 0.0f;
    double m_fWorstLossShare = 0.0;
    plUInt64 m_uiPacketsLost = 0;
    plUInt64 m_uiBudgetSkips = 0;
  };

  /// \brief Analyses the samples in [fFrom, fTo) of the capture's time; fTo <= fFrom analyses all of it. The timeline
  /// always covers the whole capture.
  void Analyze(const plNetworkProfileCapture& capture, double fFrom = 0.0, double fTo = 0.0);

  /// Publish the first 16 ranked findings from an already analysed window.
  /// Call once per chosen frame for one source. Rows represent rank, not entity identity.
  bool PublishFindings(plUInt64 uiSource = 0) const;

  /// Submit the complete category population and clock bounds of this analysis.
  bool PublishWindow() const;

  /// "Server" for a client's connection to its server, else "Connection <id>".
  static plString GetConnectionName(plUInt32 uiConnection);

  /// Capture time as "m:ss".
  static plString FormatTime(double fSeconds);

  /// "512 B/s", "3.4 kB/s", "1.25 MB/s".
  static plString FormatRate(double fBytesPerSecond);

  /// "48 B", "3.4 kB".
  static plString FormatSize(double fBytes);

  double m_fCaptureStart = 0.0;
  double m_fCaptureEnd = 0.0;
  double m_fFrom = 0.0; ///< the analysed range
  double m_fTo = 0.0;

  plDynamicArray<Second> m_Seconds;
  Summary m_Summary;
  plDynamicArray<Row> m_Objects;    ///< what is not an RPC, by object
  plDynamicArray<Row> m_Components; ///< what is not an RPC, by component type or message
  plDynamicArray<Row> m_Rpcs;       ///< by function and object
  plDynamicArray<Row> m_Categories;
  plDynamicArray<Connection> m_Connections; ///< worst round trip first
  plDynamicArray<Finding> m_Findings;       ///< problems first

private:
  void BuildTimeline(const plNetworkProfileCapture& capture);
  void BuildFindings(const plNetworkProfileCapture& capture);
};

/// Main-thread bridge for completed live pulls. Never owns a pre-existing profiling session.
class PL_NETWORKPLUGIN_DLL plNetworkFindingPublisher
{
public:
  bool Publish(const plNetworkProfileAnalysis& analysis);
  void Reset();

private:
  plUInt64 m_uiSource = 0;
  plUInt32 m_uiOwnedGeneration = 0;
  bool m_bAttempted = false;
};
