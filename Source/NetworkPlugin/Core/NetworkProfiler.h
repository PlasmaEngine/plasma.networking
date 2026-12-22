#pragma once

#include <NetworkPlugin/Core/NetworkTypes.h>
#include <NetworkPlugin/NetworkPluginDLL.h>

#include <Foundation/Containers/Deque.h>
#include <Foundation/Containers/HashTable.h>
#include <Foundation/Time/Time.h>
#include <Foundation/Types/Delegate.h>

class plNetworkPeer;
class plStreamReader;
class plStreamWriter;

/// The recording hooks exist in Debug and Development builds; Shipping compiles them out.
#if PL_ENABLED(PL_COMPILE_FOR_DEVELOPMENT)
#  define PL_NETWORK_PROFILER PL_ON
#  define PL_NETWORK_PROFILER_HOOK(code) code
#else
#  define PL_NETWORK_PROFILER PL_OFF
#  define PL_NETWORK_PROFILER_HOOK(code)
#endif

/// \brief What a message carries, from its message ID.
struct PL_NETWORKPLUGIN_DLL plNetworkTrafficCategory
{
  enum Enum : plUInt8
  {
    Protocol,    ///< handshake, disconnect, reconnect
    Time,        ///< time synchronisation
    Level,       ///< level loading
    Spawn,       ///< object spawn, despawn and ownership
    Replication, ///< component state
    Transform,   ///< transform snapshots
    Prediction,  ///< predicted input and its acknowledgements
    Rpc,
    Game,        ///< the game's own message IDs (128 and up)
    Other,
    Count
  };

  static plStringView GetName(Enum category);
};

/// \brief One tick of one connection.
struct PL_NETWORKPLUGIN_DLL plNetworkProfileConnectionSample
{
  static constexpr plUInt32 ServerConnection = 0xFFFFFFFFu; ///< a client's connection to its server

  plUInt32 m_uiConnection = 0;
  plUInt32 m_uiBytesSent = 0;         ///< message bytes handed to the driver
  plUInt32 m_uiBytesReceived = 0;     ///< message bytes the driver delivered
  plUInt32 m_uiWireBytesSent = 0;     ///< what the transport reports, with its headers, acknowledgements and resends
  plUInt32 m_uiWireBytesReceived = 0;
  plUInt16 m_uiMessagesSent = 0;
  plUInt16 m_uiMessagesReceived = 0;
  float m_fRttMs = 0.0f;
  plUInt32 m_uiPacketsLost = 0; ///< lost in this tick, as the transport counts them
};

/// \brief The bytes one entry (see plNetworkProfileEntry) moved in one tick.
struct PL_NETWORKPLUGIN_DLL plNetworkProfileEntrySample
{
  plUInt16 m_uiEntry = 0;
  bool m_bReceived = false;
  plUInt32 m_uiBytes = 0;
  plUInt32 m_uiMessages = 0;
};

/// \brief One network tick of one peer.
struct PL_NETWORKPLUGIN_DLL plNetworkProfileSample
{
  double m_fTime = 0.0;           ///< seconds since the capture started
  plUInt32 m_uiBudgetSkips = 0;   ///< updates the bandwidth budget held back in this tick
  plHybridArray<plNetworkProfileConnectionSample, 4> m_Connections;
  plHybridArray<plNetworkProfileEntrySample, 16> m_Entries;
};

/// \brief What the bytes of a sample are attributed to: a category, a component type or RPC, and the object.
struct PL_NETWORKPLUGIN_DLL plNetworkProfileEntry
{
  plNetworkTrafficCategory::Enum m_Category = plNetworkTrafficCategory::Other;
  plString m_sName;   ///< the component type, "Type.Function" for an RPC, or the message's name
  plString m_sObject; ///< the game object's name, "#<net id>" when it has none, empty for messages without an object
  bool m_bResolved = false;
};

/// \brief The last minute (by default) of one peer's traffic: per tick, per connection and per entry.
///
/// Saved as a .plNetCapture file, with a JSON summary next to it (see SaveFiles).
class PL_NETWORKPLUGIN_DLL plNetworkProfileCapture
{
public:
  plString m_sRole;
  plString m_sInstance;
  plTime m_Window = plTime::MakeFromSeconds(60);

  plDynamicArray<plNetworkProfileEntry> m_Entries;
  plDeque<plNetworkProfileSample> m_Samples;

  void Clear();

  /// Appends a sample and drops those older than the window.
  void AddSample(plNetworkProfileSample&& sample);

  double GetDuration() const;

  struct Total
  {
    plUInt16 m_uiEntry = 0;
    plUInt64 m_uiBytes = 0;
    plUInt64 m_uiMessages = 0;
  };

  /// The entries that moved the most bytes in the last fSeconds (all samples for 0), largest first.
  void GetTopEntries(double fSeconds, bool bReceived, plUInt32 uiCount, plDynamicArray<Total>& out_totals) const;

  /// Bytes per whole second over the window, oldest first; the second that is still running is not included.
  void GetBytesPerSecond(plDynamicArray<plUInt32>& out_sent, plDynamicArray<plUInt32>& out_received) const;

  struct Totals
  {
    plUInt64 m_uiBytesSent = 0;
    plUInt64 m_uiBytesReceived = 0;
    plUInt64 m_uiWireBytesSent = 0;
    plUInt64 m_uiWireBytesReceived = 0;
    plUInt64 m_uiMessagesSent = 0;
    plUInt64 m_uiMessagesReceived = 0;
    plUInt64 m_uiBudgetSkips = 0;
    plUInt64 m_uiPacketsLost = 0;
    float m_fMaxRttMs = 0.0f;
    float m_fAverageRttMs = 0.0f;
  };

  Totals GetTotals() const;

  plResult Save(plStreamWriter& inout_stream) const;
  plResult Load(plStreamReader& inout_stream);

  /// The summary: totals, overhead, peak bandwidth, round trips and the top entries in both directions.
  void WriteSummaryJson(plStringBuilder& out_sJson) const;

  /// Writes the capture to sFile (.plNetCapture) and its summary next to it (.json).
  plResult SaveFiles(plStringView sFile) const;
  static plResult LoadFile(plStringView sFile, plNetworkProfileCapture& out_capture);

  /// \brief What a message is attributed to: its message ID, the object's net ID and the RPC ID (0 for none).
  struct EntryId
  {
    plUInt8 m_uiMessageID = 0;
    plUInt32 m_uiNetID = 0;
    plUInt32 m_uiRpcID = 0;
  };

  /// \brief Finds or adds the entry for a message's attribution. Past 60000 entries, new objects share one entry per
  /// message ID.
  plUInt16 GetOrAddEntry(const EntryId& id, plNetworkTrafficCategory::Enum category);

  /// \brief The attribution an entry was added for; entries read from a file have none.
  EntryId GetEntryId(plUInt16 uiEntry) const { return uiEntry < m_EntryIds.GetCount() ? m_EntryIds[uiEntry] : EntryId(); }

private:
  plHashTable<plUInt64, plUInt16> m_EntryByKey;
  plDynamicArray<EntryId> m_EntryIds;
};

/// \brief Records what every peer sends and receives, above the driver, when Networking.Profiler.Enabled is set or
/// the process was started with -net.profile <file>.
///
/// Each message is attributed from its header: the category from its message ID, the component, object and RPC from the
/// IDs that follow it. Names are filled in at the end of the tick from the world module (EndTick), so recording a message
/// costs a hash lookup. The transport's own bytes (headers, acknowledgements, resends) come from the driver's statistics
/// per connection, so the overhead is measured, not estimated. A peer that goes away writes its capture to the
/// -net.profile file.
class PL_NETWORKPLUGIN_DLL plNetworkProfiler
{
public:
  static bool IsEnabled();
  static void SetEnabled(bool bEnabled);

  /// Explicit opt-in after StartSession. Re-register after SDK restart.
  static plUInt64 RegisterTrafficTab();

  static void RecordSend(const plNetworkPeer* pPeer, plArrayPtr<const plUInt8> message, bool bToServer, plArrayPtr<const plNetworkConnection> targets);
  static void RecordReceive(const plNetworkPeer* pPeer, const plNetworkConnection& sender, plArrayPtr<const plUInt8> message);

  /// Names an entry: category, the object's net ID (0 for none) and the RPC ID (0 for none).
  using NameResolver = plDelegate<void(plNetworkTrafficCategory::Enum category, plUInt32 uiNetID, plUInt32 uiRpcID, plStringBuilder& out_sName, plStringBuilder& out_sObject)>;

  /// \brief Closes the peer's tick: reads the driver's statistics per connection and names the new entries.
  static void EndTick(const plNetworkPeer* pPeer, plUInt32 uiBudgetSkipsTotal, const NameResolver& resolver);

  /// \brief The peer is going away; its capture is written to the -net.profile file when one was given.
  static void RemovePeer(const plNetworkPeer* pPeer);

  /// \brief Calls func with the peer's capture under the profiler's lock; nothing when the peer has none.
  static void ReadCapture(const plNetworkPeer* pPeer, const plDelegate<void(const plNetworkProfileCapture&)>& func);

  /// \brief The live part of the status file: bytes per second over the window and the top entries of the last 5 s.
  static void GetLiveSummaryJson(const plNetworkPeer* pPeer, plStringBuilder& out_sJson);

  static plResult SaveCapture(const plNetworkPeer* pPeer, plStringView sFile);
  static void Reset(const plNetworkPeer* pPeer);

  /// The file given with -net.profile, empty without one.
  static plString GetCaptureFile();

  /// \brief The category and attribution of a message, from its header. Public for the tests.
  static plNetworkTrafficCategory::Enum ClassifyMessage(plArrayPtr<const plUInt8> message, plNetworkProfileCapture::EntryId& out_id);

  /// \brief The name of a message ID ("ObjectReplicate", "Message 130").
  static plString GetMessageName(plUInt8 uiMessageID);
};
