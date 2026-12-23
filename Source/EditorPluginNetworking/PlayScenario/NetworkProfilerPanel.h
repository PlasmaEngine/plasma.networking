#pragma once

#include <EditorUi/Content.h>
#include <EditorUi/Runtime.h>
#include <Foundation/Threading/JobSystem.h>
#include <Foundation/Types/SharedPtr.h>
#include <Foundation/Types/UniquePtr.h>
#include <GameUiPlugin/Elements/UiDrawList.h>
#include <GameUiPlugin/Resources/UiDocumentResource.h>
#include <NetworkPlugin/Core/NetworkProfileAnalysis.h>

class plEditorUiTable;
class plEditorUiTabs;
class plEditorUiSearchField;
struct plEditorUiTableEvent;
struct plEditorUiSearchFieldEvent;
struct plEditorUiPointerEvent;

/// \brief The network profiler ("Panel.NetworkProfiler"): what an instance of a Play Scenario, or a saved capture,
/// sent and received, and what stands out.
///
/// The instances are listed on the left, with Open capture under them. For the one selected the panel shows its whole
/// capture: the instance saves it (net.profile save, over its admin console) four times a second while Live is on, the
/// panel loads it on a worker thread and analyses it with plNetworkProfileAnalysis. An instance that ended shows the
/// capture it wrote; Open capture shows any .plNetCapture.
///
/// At the top, a summary strip (rates, round trip, loss, overhead, budget holds, messages) and a timeline of the last 60
/// seconds in quarter-second steps, in two lanes: bandwidth (sent or received, picked with the Sent and Received buttons,
/// stacked by category, the rate averaged over the second up to each point) with amber marks where the budget held
/// updates back, and the worst connection's round trip with red marks where packets were lost. Hovering shows the
/// numbers at a point; dragging selects a range,
/// which everything else then shows; a double-click clears it. Below, tabs: Findings (each with Show, which selects the
/// row and range it is about), Objects, Components, RPCs, Connections and Categories as sortable, filtered tables. The
/// toolbar pauses the view, picks the window, changes the instance's conditions, adds a lag spike, disconnects a client
/// and saves the capture.
class plNetworkProfilerPanel : public plEditorUiContent
{
public:
  plNetworkProfilerPanel();
  ~plNetworkProfilerPanel();

  static constexpr const char* PanelId = "Panel.NetworkProfiler";

  static void Register();
  static void Unregister();

  enum class Tab : plUInt8
  {
    Findings,
    Objects,
    Components,
    Rpcs,
    Connections,
    Categories,
    Count
  };

protected:
  virtual void OnUiUpdate() override;
  virtual void OnUiEvent(const plMsgUiEvent& event) override;
  virtual void OnPointerLeft() override;

private:
  class Adapter;
  friend class Adapter;
  struct PullJob;

  void BuildDocument();
  plUiDocumentResourceHandle BuildInstanceRowTemplate();
  plUiDocumentResourceHandle BuildFindingRowTemplate(float fWidth);
  void SetTableColumns();

  /// The instance list, the toolbar's state, the findings list and the tab counts.
  void RefreshBindings();

  /// Analyses the capture over the selected range or the window, then refreshes the tables and draws.
  void Analyze();
  void Draw();
  void DrawSummary(const plRectFloat& area);
  void DrawTimeline(const plRectFloat& area);
  void DrawLegend(const plRectFloat& area);

  /// Every quarter second: takes a finished pull, follows the instances and starts the next pull.
  void Tick();
  void UpdateSource();
  void StartPull();
  void FinishPull();
  void LoadFile(plStringView sFile);
  void SelectInstance(plUInt32 uiInstance);
  void ShowFinding(plUInt32 uiFinding);
  void SetTab(Tab tab);

  void RunCommand(plStringView sCommand);
  void SaveCapture();
  void OpenCapture();

  void OnPointer(const plEditorUiPointerEvent& event);
  void OnTableEvent(const plEditorUiTableEvent& e);
  void OnSearchEvent(const plEditorUiSearchFieldEvent& e);
  void OnTabChanged(plUInt32 uiTab);

  /// The analysed range: the selection, or the window's last seconds of the capture; both 0 for all of it.
  void GetRange(double& out_fFrom, double& out_fTo) const;

  /// The time the timeline spans: at least the profiler's 60 seconds, ending with the capture's last second, so a short
  /// capture fills it from the right instead of stretching over it.
  void GetTimelineSpan(double& out_fStart, double& out_fEnd) const;

  /// The capture time under a horizontal position in the drawing, clamped to the capture.
  double TimeAt(float x) const;

  /// The timeline's bin under a horizontal position in the drawing, or -1.
  plInt32 BinAt(float x) const;

  /// \brief A quarter second of the capture, for the timeline.
  struct ChartBin
  {
    plUInt32 m_Sent[plNetworkTrafficCategory::Count] = {};
    plUInt32 m_Received[plNetworkTrafficCategory::Count] = {};
    plUInt32 m_uiSent = 0;
    plUInt32 m_uiReceived = 0;
    plUInt32 m_uiMessages = 0;
    plUInt32 m_uiLost = 0;
    plUInt32 m_uiSkips = 0;
    float m_fMaxRttMs = 0.0f;
  };

  /// Sorts the capture's samples into m_Bins; the bin still running at the end is left out.
  void BuildBins();

  /// Bytes sent and received a second, over the second that ends with the bin.
  void GetRates(plUInt32 uiBin, double& out_fSent, double& out_fReceived) const;

  /// Where the numbers come from, for the toolbar.
  plString GetSourceText() const;

  enum class Source : plUInt8
  {
    None,
    Instance, ///< m_uiSelected, live while it runs, its capture file once it ended
    File,     ///< m_sFile
  };

  Source m_Source = Source::None;
  plUInt32 m_uiSelected = 0;
  plTime m_SelectedLaunched; ///< tells a new session's instance from the one selected
  plString m_sFile;          ///< the capture file shown (Source::File, or the ended instance's)

  plNetworkProfileCapture m_Capture;
  plNetworkProfileAnalysis m_Analysis;
  plNetworkFindingPublisher m_FindingPublisher;
  bool m_bWindowPending = false;
  plTime m_LastPublication = plTime::MakeZero();
  bool m_bLive = true;
  plUInt32 m_uiWindowSeconds = 60;
  bool m_bHasSelection = false;
  double m_fSelectFrom = 0.0;
  double m_fSelectTo = 0.0;
  double m_fDragStart = -1.0;  ///< capture time where a drag in the timeline began; below 0: none
  plInt32 m_iHoverBin = -1;    ///< index into m_Bins
  bool m_bShowReceived = false; ///< the bandwidth graph shows received bytes, not sent ones
  plDynamicArray<ChartBin> m_Bins;
  double m_fBinsStart = 0.0;

  plSharedPtr<PullJob> m_pPull; ///< the capture being fetched
  Plasma::JobHandle m_PullTask; ///< the job of the last pull, waited for when the panel goes away
  plTime m_LastPull;
  plString m_sPullError;

  Tab m_Tab = Tab::Findings;
  plUniquePtr<Adapter> m_pAdapter;
  plUniquePtr<plEditorUiTable> m_pTable;
  plUniquePtr<plEditorUiTabs> m_pTabs;
  plUniquePtr<plEditorUiSearchField> m_pSearch;
  plString m_sFilter;
  plString m_sSelectKey; ///< the row Show asked for, selected once the table has it
  plString m_sTabCounts; ///< the counts the tabs were built with

  bool m_bBuilt = false;
  plVec2 m_vBuiltSize = plVec2::MakeZero();
  plUInt32 m_uiSeenVersion = 0;
  plString m_sLastReply;
  plRectFloat m_CanvasRect = plRectFloat(0, 0, 0, 0); ///< the drawing, in surface units
  plRectFloat m_PlotRect = plRectFloat(0, 0, 0, 0);   ///< the timeline's bars, in drawing units
  plUiDrawListWriter m_Writer;

  plEditorUiTimerGroup m_Timers;
  plEventSubscriptionID m_PointerSubscription = 0;
  plEventSubscriptionID m_TableSubscription = 0;
  plEventSubscriptionID m_SearchSubscription = 0;
  plEventSubscriptionID m_TabSubscription = 0;
};
