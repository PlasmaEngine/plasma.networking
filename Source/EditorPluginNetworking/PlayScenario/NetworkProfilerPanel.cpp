#include <EditorPluginNetworking/EditorPluginNetworkingPCH.h>

#include <EditorPluginNetworking/PlayScenario/NetworkProfilerPanel.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioRunner.h>
#include <EditorUi/SearchField.h>
#include <EditorUi/Surface.h>
#include <EditorUi/Table.h>
#include <EditorUi/Tabs.h>
#include <EditorUi/Widgets.h>
#include <Foundation/IO/OSFile.h>
#include <Foundation/Math/ColorScheme.h>
#include <Foundation/Threading/AtomicInteger.h>
#include <Foundation/Threading/DelegateTask.h>
#include <Foundation/Threading/TaskSystem.h>
#include <Foundation/Types/RefCounted.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <GameUiPlugin/Components/UiMessages.h>
#include <GameUiPlugin/Elements/UiElements.h>
#include <GuiFoundation/Dialogs/FileDialog.h>
#include <GuiFoundation/EngineUi/ApplicationPanels.h>

using Analysis = plNetworkProfileAnalysis;

namespace
{
  constexpr float s_fListWidth = 180.0f;
  constexpr float s_fProfilerToolbarHeight = 30.0f;
  constexpr float s_fInstanceRowHeight = 34.0f;
  constexpr float s_fFindingRowHeight = 46.0f;
  constexpr float s_fSummaryHeight = 44.0f;
  constexpr float s_fLegendHeight = 22.0f;
  constexpr float s_fAxisWidth = 58.0f;
  constexpr float s_fRttAxisWidth = 46.0f;
  constexpr float s_fOpenAreaHeight = 62.0f;
  constexpr float s_fSearchWidth = 320.0f;
  constexpr double s_fTimelineSeconds = 60.0; ///< what the profiler keeps
  const plTime s_PullInterval = plTime::MakeFromSeconds(1.0);
  const plTime s_ProfilerTick = plTime::MakeFromMilliseconds(250);

  const plHashedString s_sDrawingEntry = plMakeHashedString("Profiler.Drawing");

  constexpr const char* s_szCaptureFilter = "Network captures (*.plNetCapture)";

  struct Condition
  {
    const char* m_szLabel;
    const char* m_szPreset;
  };

  constexpr Condition s_Conditions[] = {
    {"Ideal", "none"},
    {"LAN", "lan"},
    {"Broadband", "broadband"},
    {"Mobile 4G", "mobile4g"},
    {"Bad", "bad"},
  };

  constexpr plUInt32 s_WindowChoices[] = {10, 30, 60};

  void Place(plUiElement* pElement, float x, float y, float fWidth, float fHeight)
  {
    pElement->m_vAnchorMin = pElement->m_vAnchorMax = plVec2::MakeZero();
    pElement->m_vOffsets = plVec4(x, y, fWidth, fHeight);
  }

  plColorGammaUB CategoryColor(plUInt32 uiCategory)
  {
    switch (uiCategory)
    {
      case plNetworkTrafficCategory::Transform:
        return plColorScheme::LightUI(plColorScheme::Blue);
      case plNetworkTrafficCategory::Replication:
        return plColorScheme::LightUI(plColorScheme::Teal);
      case plNetworkTrafficCategory::Rpc:
        return plColorScheme::LightUI(plColorScheme::Violet);
      case plNetworkTrafficCategory::Spawn:
        return plColorScheme::LightUI(plColorScheme::Lime);
      case plNetworkTrafficCategory::Prediction:
        return plColorScheme::LightUI(plColorScheme::Cyan);
      case plNetworkTrafficCategory::Game:
        return plColorScheme::LightUI(plColorScheme::Pink);
      case plNetworkTrafficCategory::Level:
        return plColorScheme::LightUI(plColorScheme::Grape);
      case plNetworkTrafficCategory::Time:
        return plColorScheme::LightUI(plColorScheme::Indigo);
      case plNetworkTrafficCategory::Protocol:
        return plColorScheme::LightUI(plColorScheme::Gray);
      default:
        return plColorScheme::DarkUI(plColorScheme::Gray);
    }
  }

  plString FormatPercent(double fShare)
  {
    plStringBuilder s;
    s.SetFormat("{} %", plArgF(fShare * 100.0, fShare < 0.1 ? 1 : 0));
    return s;
  }

  plString FormatMs(float fMs)
  {
    plStringBuilder s;
    s.SetFormat("{} ms", plArgF(fMs, 0));
    return s;
  }

  plString FormatPerSecond(double fValue)
  {
    plStringBuilder s;
    s.SetFormat("{}", plArgF(fValue, fValue < 10.0 ? 1 : 0));
    return s;
  }

  plColorGammaUB WithAlpha(plColorGammaUB color, plUInt8 uiAlpha)
  {
    color.a = uiAlpha;
    return color;
  }

  // the table columns of each tab

  enum class Column : plUInt8
  {
    Name,
    Object,
    Category,
    Objects,
    Sent,
    Received,
    Messages,
    Calls,
    AverageSize,
    Share,
    Connection,
    AverageRtt,
    MedianRtt,
    MaxRtt,
    Jitter,
    Lost,
    Loss,
    Overhead,
  };

  struct ColumnDesc
  {
    Column m_Column;
    const char* m_szTitle;
    float m_fWidth;
  };

  constexpr ColumnDesc s_ObjectColumns[] = {
    {Column::Object, "Object", 180.0f},
    {Column::Name, "Component or message", 200.0f},
    {Column::Category, "Category", 100.0f},
    {Column::Sent, "Sent", 90.0f},
    {Column::Received, "Received", 90.0f},
    {Column::Messages, "Messages/s", 90.0f},
    {Column::AverageSize, "Avg size", 80.0f},
    {Column::Share, "Share", 70.0f},
  };

  constexpr ColumnDesc s_ComponentColumns[] = {
    {Column::Name, "Component or message", 220.0f},
    {Column::Category, "Category", 100.0f},
    {Column::Objects, "Objects", 70.0f},
    {Column::Sent, "Sent", 90.0f},
    {Column::Received, "Received", 90.0f},
    {Column::Messages, "Messages/s", 90.0f},
    {Column::AverageSize, "Avg size", 80.0f},
    {Column::Share, "Share", 70.0f},
  };

  constexpr ColumnDesc s_RpcColumns[] = {
    {Column::Name, "RPC", 220.0f},
    {Column::Object, "Object", 180.0f},
    {Column::Calls, "Calls/s", 80.0f},
    {Column::Sent, "Sent", 90.0f},
    {Column::Received, "Received", 90.0f},
    {Column::AverageSize, "Avg size", 80.0f},
    {Column::Share, "Share", 70.0f},
  };

  constexpr ColumnDesc s_ConnectionColumns[] = {
    {Column::Connection, "Connection", 140.0f},
    {Column::Sent, "Sent", 90.0f},
    {Column::Received, "Received", 90.0f},
    {Column::AverageRtt, "Avg RTT", 80.0f},
    {Column::MedianRtt, "Median RTT", 90.0f},
    {Column::MaxRtt, "Max RTT", 80.0f},
    {Column::Jitter, "Jitter", 70.0f},
    {Column::Lost, "Lost", 60.0f},
    {Column::Loss, "Loss", 60.0f},
    {Column::Overhead, "Overhead", 80.0f},
  };

  constexpr ColumnDesc s_CategoryColumns[] = {
    {Column::Category, "Category", 160.0f},
    {Column::Sent, "Sent", 90.0f},
    {Column::Received, "Received", 90.0f},
    {Column::Messages, "Messages/s", 90.0f},
    {Column::AverageSize, "Avg size", 80.0f},
    {Column::Share, "Share", 70.0f},
  };

  plArrayPtr<const ColumnDesc> GetColumnDescs(plNetworkProfilerPanel::Tab tab)
  {
    switch (tab)
    {
      case plNetworkProfilerPanel::Tab::Objects:
        return s_ObjectColumns;
      case plNetworkProfilerPanel::Tab::Components:
        return s_ComponentColumns;
      case plNetworkProfilerPanel::Tab::Rpcs:
        return s_RpcColumns;
      case plNetworkProfilerPanel::Tab::Connections:
        return s_ConnectionColumns;
      case plNetworkProfilerPanel::Tab::Categories:
        return s_CategoryColumns;
      default:
        return {};
    }
  }

  bool IsTextColumn(Column column)
  {
    return column == Column::Name || column == Column::Object || column == Column::Category || column == Column::Connection;
  }

  const char* GetTabName(plNetworkProfilerPanel::Tab tab)
  {
    switch (tab)
    {
      case plNetworkProfilerPanel::Tab::Findings:
        return "Findings";
      case plNetworkProfilerPanel::Tab::Objects:
        return "Objects";
      case plNetworkProfilerPanel::Tab::Components:
        return "Components";
      case plNetworkProfilerPanel::Tab::Rpcs:
        return "RPCs";
      case plNetworkProfilerPanel::Tab::Connections:
        return "Connections";
      case plNetworkProfilerPanel::Tab::Categories:
        return "Categories";
      default:
        return "";
    }
  }

  plNetworkProfilerPanel::Tab GetTabOf(Analysis::Table table)
  {
    switch (table)
    {
      case Analysis::Table::Objects:
        return plNetworkProfilerPanel::Tab::Objects;
      case Analysis::Table::Components:
        return plNetworkProfilerPanel::Tab::Components;
      case Analysis::Table::Rpcs:
        return plNetworkProfilerPanel::Tab::Rpcs;
      case Analysis::Table::Connections:
        return plNetworkProfilerPanel::Tab::Connections;
      case Analysis::Table::Categories:
        return plNetworkProfilerPanel::Tab::Categories;
      default:
        return plNetworkProfilerPanel::Tab::Findings;
    }
  }

  bool HasEnded(plPlayScenarioRunner::State state)
  {
    return state == plPlayScenarioRunner::State::Exited || state == plPlayScenarioRunner::State::Crashed || state == plPlayScenarioRunner::State::Stopped || state == plPlayScenarioRunner::State::Failed;
  }
} // namespace

//////////////////////////////////////////////////////////////////////////

/// A capture fetched on a worker thread: the instance saves it, the worker loads it.
struct plNetworkProfilerPanel::PullJob : public plRefCounted
{
  plUInt32 m_uiInstance = 0;
  plTime m_Launched;
  plUInt16 m_uiPort = 0;
  plString m_sToken;
  plString m_sFile;

  plNetworkProfileCapture m_Capture;
  plString m_sError;
  plAtomicBool m_bDone;
};

//////////////////////////////////////////////////////////////////////////

/// The rows of the current table tab that pass the filter, in the order the user sorted them.
class plNetworkProfilerPanel::Adapter : public plEditorUiTableAdapter
{
public:
  explicit Adapter(plNetworkProfilerPanel& ref_panel)
    : m_Panel(ref_panel)
  {
  }

  void Rebuild()
  {
    m_Rows.Clear();

    const plUInt32 uiCount = GetSourceCount();
    const plArrayPtr<const ColumnDesc> columns = GetColumnDescs(m_Panel.m_Tab);

    for (plUInt32 i = 0; i < uiCount; ++i)
    {
      bool bPass = m_Panel.m_sFilter.IsEmpty();
      for (plUInt32 c = 0; c < columns.GetCount() && !bPass; ++c)
      {
        if (IsTextColumn(columns[c].m_Column) && GetText(i, columns[c].m_Column).FindSubString_NoCase(m_Panel.m_sFilter) != nullptr)
          bPass = true;
      }

      if (bPass)
        m_Rows.PushBack(i);
    }

    ApplySort();
  }

  void ResetSort() { m_iSortColumn = -1; }

  /// The display row of the entry a finding names, or -1.
  plInt32 FindRow(plStringView sKey) const
  {
    for (plUInt32 r = 0; r < m_Rows.GetCount(); ++r)
    {
      if (m_Panel.m_Tab == Tab::Connections)
      {
        if (m_Panel.m_Analysis.m_Connections[m_Rows[r]].GetName() == sKey)
          return static_cast<plInt32>(r);
      }
      else if (const plDynamicArray<Analysis::Row>* pRows = GetRows())
      {
        if ((*pRows)[m_Rows[r]].GetKey() == sKey)
          return static_cast<plInt32>(r);
      }
    }
    return -1;
  }

  virtual plUInt32 GetRowCount() const override { return m_Rows.GetCount(); }

  virtual plString GetCell(plUInt32 uiRow, plUInt32 uiColumn) const override
  {
    const plArrayPtr<const ColumnDesc> columns = GetColumnDescs(m_Panel.m_Tab);
    if (uiRow >= m_Rows.GetCount() || uiColumn >= columns.GetCount())
      return {};

    return GetText(m_Rows[uiRow], columns[uiColumn].m_Column);
  }

  virtual plEditorUiTableTone GetCellTone(plUInt32 uiRow, plUInt32 uiColumn) const override
  {
    const plArrayPtr<const ColumnDesc> columns = GetColumnDescs(m_Panel.m_Tab);
    if (uiRow >= m_Rows.GetCount() || uiColumn >= columns.GetCount())
      return plEditorUiTableTone::None;

    const plUInt32 uiIndex = m_Rows[uiRow];
    const Column column = columns[uiColumn].m_Column;

    if (m_Panel.m_Tab == Tab::Connections)
    {
      const Analysis::Connection& connection = m_Panel.m_Analysis.m_Connections[uiIndex];
      if (column == Column::MaxRtt && connection.m_fMaxRttMs >= Analysis::RttSpikeMs)
        return plEditorUiTableTone::Bad;
      if ((column == Column::Loss || column == Column::Lost) && connection.m_fLossShare >= Analysis::LossShare)
        return plEditorUiTableTone::Bad;
      if (column == Column::Overhead && connection.m_fOverheadShare >= Analysis::OverheadShare)
        return plEditorUiTableTone::Active;
      return plEditorUiTableTone::None;
    }

    const plDynamicArray<Analysis::Row>* pRows = GetRows();
    if (pRows == nullptr)
      return plEditorUiTableTone::None;

    const Analysis::Row& row = (*pRows)[uiIndex];
    if (column == Column::Share && m_Panel.m_Tab != Tab::Categories)
    {
      const double fLimit = m_Panel.m_Tab == Tab::Components ? Analysis::TypeShare : Analysis::ObjectShare;
      if (row.m_fShare >= fLimit)
        return plEditorUiTableTone::Active;
    }
    if (column == Column::Calls && row.m_fMessagesPerSecond >= Analysis::RpcCallsPerSecond)
      return plEditorUiTableTone::Active;

    return plEditorUiTableTone::None;
  }

  virtual void Sort(plUInt32 uiColumn, bool bAscending) override
  {
    m_iSortColumn = static_cast<plInt32>(uiColumn);
    m_bAscending = bAscending;
    ApplySort();
  }

private:
  const plDynamicArray<Analysis::Row>* GetRows() const
  {
    switch (m_Panel.m_Tab)
    {
      case Tab::Objects:
        return &m_Panel.m_Analysis.m_Objects;
      case Tab::Components:
        return &m_Panel.m_Analysis.m_Components;
      case Tab::Rpcs:
        return &m_Panel.m_Analysis.m_Rpcs;
      case Tab::Categories:
        return &m_Panel.m_Analysis.m_Categories;
      default:
        return nullptr;
    }
  }

  plUInt32 GetSourceCount() const
  {
    if (m_Panel.m_Tab == Tab::Connections)
      return m_Panel.m_Analysis.m_Connections.GetCount();
    if (const plDynamicArray<Analysis::Row>* pRows = GetRows())
      return pRows->GetCount();
    return 0;
  }

  double GetValue(plUInt32 uiIndex, Column column) const
  {
    if (m_Panel.m_Tab == Tab::Connections)
    {
      const Analysis::Connection& connection = m_Panel.m_Analysis.m_Connections[uiIndex];
      switch (column)
      {
        case Column::Sent:
          return connection.m_fSentPerSecond;
        case Column::Received:
          return connection.m_fReceivedPerSecond;
        case Column::AverageRtt:
          return connection.m_fAverageRttMs;
        case Column::MedianRtt:
          return connection.m_fMedianRttMs;
        case Column::MaxRtt:
          return connection.m_fMaxRttMs;
        case Column::Jitter:
          return connection.m_fJitterMs;
        case Column::Lost:
          return static_cast<double>(connection.m_uiPacketsLost);
        case Column::Loss:
          return connection.m_fLossShare;
        case Column::Overhead:
          return connection.m_fOverheadShare;
        default:
          return 0.0;
      }
    }

    const Analysis::Row& row = (*GetRows())[uiIndex];
    switch (column)
    {
      case Column::Objects:
        return row.m_uiObjects;
      case Column::Sent:
        return row.m_fSentPerSecond;
      case Column::Received:
        return row.m_fReceivedPerSecond;
      case Column::Messages:
      case Column::Calls:
        return row.m_fMessagesPerSecond;
      case Column::AverageSize:
        return row.m_fAverageSize;
      case Column::Share:
        return row.m_fShare;
      default:
        return 0.0;
    }
  }

  plString GetText(plUInt32 uiIndex, Column column) const
  {
    if (m_Panel.m_Tab == Tab::Connections)
    {
      const Analysis::Connection& connection = m_Panel.m_Analysis.m_Connections[uiIndex];
      switch (column)
      {
        case Column::Connection:
          return connection.GetName();
        case Column::Sent:
        case Column::Received:
          return Analysis::FormatRate(GetValue(uiIndex, column));
        case Column::AverageRtt:
        case Column::MedianRtt:
        case Column::MaxRtt:
        case Column::Jitter:
          return FormatMs(static_cast<float>(GetValue(uiIndex, column)));
        case Column::Lost:
        {
          plStringBuilder s;
          s.SetFormat("{}", connection.m_uiPacketsLost);
          return s;
        }
        case Column::Loss:
        case Column::Overhead:
          return FormatPercent(GetValue(uiIndex, column));
        default:
          return {};
      }
    }

    const Analysis::Row& row = (*GetRows())[uiIndex];
    switch (column)
    {
      case Column::Name:
        return row.m_sName;
      case Column::Object:
        return row.m_sObject;
      case Column::Category:
        return plNetworkTrafficCategory::GetName(row.m_Category);
      case Column::Objects:
      {
        plStringBuilder s;
        s.SetFormat("{}", row.m_uiObjects);
        return s;
      }
      case Column::Sent:
      case Column::Received:
        return Analysis::FormatRate(GetValue(uiIndex, column));
      case Column::Messages:
      case Column::Calls:
        return FormatPerSecond(row.m_fMessagesPerSecond);
      case Column::AverageSize:
        return Analysis::FormatSize(row.m_fAverageSize);
      case Column::Share:
        return FormatPercent(row.m_fShare);
      default:
        return {};
    }
  }

  void ApplySort()
  {
    const plArrayPtr<const ColumnDesc> columns = GetColumnDescs(m_Panel.m_Tab);
    if (m_iSortColumn < 0 || static_cast<plUInt32>(m_iSortColumn) >= columns.GetCount())
      return;

    const Column column = columns[m_iSortColumn].m_Column;
    const bool bText = IsTextColumn(column);
    const bool bAscending = m_bAscending;

    m_Rows.Sort([&](plUInt32 a, plUInt32 b)
      {
        int iOrder = 0;
        if (bText)
          iOrder = GetText(a, column).Compare_NoCase(GetText(b, column));
        else
        {
          const double fA = GetValue(a, column);
          const double fB = GetValue(b, column);
          iOrder = fA < fB ? -1 : (fA > fB ? 1 : 0);
        }

        if (iOrder == 0)
          return a < b; // the analysis' order among equals
        return bAscending ? iOrder < 0 : iOrder > 0;
      });
  }

  plNetworkProfilerPanel& m_Panel;
  plDynamicArray<plUInt32> m_Rows; ///< indices into the tab's rows or connections
  plInt32 m_iSortColumn = -1;
  bool m_bAscending = true;
};

//////////////////////////////////////////////////////////////////////////

plNetworkProfilerPanel::plNetworkProfilerPanel()
  : plEditorUiContent("NetworkProfiler")
{
  m_pAdapter = PL_DEFAULT_NEW(Adapter, *this);

  if (!IsReady())
    return;

  m_pTable = PL_DEFAULT_NEW(plEditorUiTable, *GetSurface(), "Profiler.Table", *m_pAdapter);
  m_TableSubscription = m_pTable->m_Events.AddEventHandler(plMakeDelegate(&plNetworkProfilerPanel::OnTableEvent, this));

  m_pTabs = PL_DEFAULT_NEW(plEditorUiTabs, *GetSurface(), "Profiler.Tabs");
  m_TabSubscription = m_pTabs->m_CurrentChanged.AddEventHandler(plMakeDelegate(&plNetworkProfilerPanel::OnTabChanged, this));

  m_pSearch = PL_DEFAULT_NEW(plEditorUiSearchField, *GetSurface(), "Profiler.Search");
  m_SearchSubscription = m_pSearch->m_Events.AddEventHandler(plMakeDelegate(&plNetworkProfilerPanel::OnSearchEvent, this));

  m_PointerSubscription = GetSurface()->m_PointerEvents.AddEventHandler(plMakeDelegate(&plNetworkProfilerPanel::OnPointer, this));

  SetTableColumns();

  m_Timers.Start(s_ProfilerTick, [this]()
    { Tick(); },
    true);
}

plNetworkProfilerPanel::~plNetworkProfilerPanel()
{
  m_Timers.StopAll();

  // a pull still running finishes on its own: the job is shared with its task
  m_pPull.Clear();

  if (IsReady())
  {
    GetSurface()->m_PointerEvents.RemoveEventHandler(m_PointerSubscription);
    m_pSearch->m_Events.RemoveEventHandler(m_SearchSubscription);
    m_pTabs->m_CurrentChanged.RemoveEventHandler(m_TabSubscription);
    m_pTable->m_Events.RemoveEventHandler(m_TableSubscription);
  }

  m_pTable.Clear();
}

void plNetworkProfilerPanel::Register()
{
  plEditorUiApplicationPanels::SetIcon(PanelId, plEditorUi::IconPath(plEditorUi::Icon::Render));
  plEditorUiApplicationPanels::SetTitle(PanelId, "Network Profiler");

  plEditorUiApplicationPanelDesc desc;
  desc.m_sId = PanelId;
  desc.m_sTabWith = "Panel.Log";
  desc.m_Role = plEditorUiDockRole::Bottom;
  desc.m_bOpenByDefault = false;
  desc.m_CreateContent = []() -> plUniquePtr<plEditorUiContent>
  { return PL_DEFAULT_NEW(plNetworkProfilerPanel); };
  plEditorUiApplicationPanels::Register(desc);
}

void plNetworkProfilerPanel::Unregister()
{
  plEditorUiApplicationPanels::Unregister(PanelId);
}

//////////////////////////////////////////////////////////////////////////
// Building

void plNetworkProfilerPanel::SetTableColumns()
{
  if (m_pTable == nullptr)
    return;

  const plArrayPtr<const ColumnDesc> descs = GetColumnDescs(m_Tab);
  if (descs.IsEmpty())
    return;

  plHybridArray<plEditorUiTableColumn, 12> columns;
  for (const ColumnDesc& desc : descs)
  {
    plEditorUiTableColumn& column = columns.ExpandAndGetRef();
    column.m_sTitle = desc.m_szTitle;
    column.m_fWidth = desc.m_fWidth;
    column.m_bRightAligned = !IsTextColumn(desc.m_Column);
  }

  plStringBuilder sKey("NetworkProfiler/", GetTabName(m_Tab));
  m_pTable->SetPersistKey(sKey);
  m_pTable->SetColumns(columns);
}

plUiDocumentResourceHandle plNetworkProfilerPanel::BuildInstanceRowTemplate()
{
  using namespace plEditorUi;

  plUiPanel* row = Panel();
  row->m_Color = plColorGammaUB(0, 0, 0, 0);

  // the selection fill, tinted per row
  plUiBoundImage* fill = PL_DEFAULT_NEW(plUiBoundImage);
  row->m_Children.PushBack(fill);
  fill->m_BrushMode = plUiBrushMode::Solid;
  fill->m_Color = plColorGammaUB(255, 255, 255, 255);
  fill->m_sTintBinding = "Fill";
  Fill(fill);

  plUiText* name = Text(row, "", "Name");
  name->m_vAnchorMax.y = 0;
  name->m_vOffsets = plVec4(12, 3, 20, 16);
  name->m_uiFontSize = FontSize - 1;

  plUiText* line = Text(row, "", "Line");
  line->m_vAnchorMax.y = 0;
  line->m_vOffsets = plVec4(12, 18, 20, 13);
  line->m_uiFontSize = FontSize - 3;
  line->m_Color = Dim();

  // the whole row selects
  plUiButton* select = Button(row, "", "Profiler.select");
  select->ClearChildren();
  select->m_Color = plColorGammaUB(0, 0, 0, 0);
  select->m_HoverColor = plColorGammaUB(255, 255, 255, 10);
  select->m_PressedColor = plColorGammaUB(255, 255, 255, 20);
  Fill(select);

  return Finish(row);
}

plUiDocumentResourceHandle plNetworkProfilerPanel::BuildFindingRowTemplate(float fWidth)
{
  using namespace plEditorUi;

  const float fRowWidth = plMath::Max(200.0f, fWidth - ScrollbarGutter);

  plUiPanel* row = Panel();
  row->m_Color = plColorGammaUB(0, 0, 0, 0);

  // the severity
  plUiBoundImage* tone = PL_DEFAULT_NEW(plUiBoundImage);
  row->m_Children.PushBack(tone);
  tone->m_BrushMode = plUiBrushMode::Solid;
  tone->m_Color = plColorGammaUB(255, 255, 255, 255);
  tone->m_sTintBinding = "Tone";
  Place(tone, 6.0f, 7.0f, 3.0f, s_fFindingRowHeight - 14.0f);

  plUiText* title = Text(row, "", "Title");
  Place(title, 18.0f, 5.0f, fRowWidth - 110.0f, 18.0f);
  title->m_uiFontSize = FontSize - 1;
  title->m_Overflow = plUiTextOverflow::Ellipsis;

  plUiText* detail = Text(row, "", "Detail");
  Place(detail, 18.0f, 23.0f, fRowWidth - 110.0f, 16.0f);
  detail->m_uiFontSize = FontSize - 2;
  detail->m_Color = Muted();
  detail->m_Overflow = plUiTextOverflow::Ellipsis;

  plUiButton* show = TextButton(row, "Show", "Profiler.show");
  Place(show, fRowWidth - 76.0f, 12.0f, 60.0f, 22.0f);

  plUiPanel* rule = Panel(row);
  Place(rule, 0.0f, s_fFindingRowHeight - 1.0f, fRowWidth, 1.0f);
  rule->m_Color = Line();

  return Finish(row);
}

void plNetworkProfilerPanel::BuildDocument()
{
  using namespace plEditorUi;

  m_bBuilt = true;

  const plVec2 vSize = GetSurface()->GetLogicalSize();
  m_vBuiltSize = vSize;

  plBlackboard& board = GetSurface()->GetBlackboard();

  plUiPanel* root = Panel();
  root->m_Color = Background();

  // the instances, and Open capture under them
  {
    plUiPanel* listArea = Panel(root);
    Place(listArea, 0, 0, s_fListWidth, vSize.y);
    listArea->m_Color = Surface();

    plUiPanel* rows = Panel(listArea);
    Place(rows, 0, 0, s_fListWidth, plMath::Max(0.0f, vSize.y - s_fOpenAreaHeight));
    rows->m_Color = plColorGammaUB(0, 0, 0, 0);
    rows->m_bClipChildren = true;

    plUiItemList* list = List(rows, "Profiler.Rows", BuildInstanceRowTemplate(), s_fInstanceRowHeight);
    list->m_Color = plColorGammaUB(0, 0, 0, 0);

    const float fOpenTop = plMath::Max(0.0f, vSize.y - s_fOpenAreaHeight);

    plUiPanel* openRule = Panel(listArea);
    Place(openRule, 0, fOpenTop, s_fListWidth, 1.0f);
    openRule->m_Color = Line();

    plUiText* file = Text(listArea, "", "Profiler.FileName");
    Place(file, 10.0f, fOpenTop + 6.0f, s_fListWidth - 20.0f, 16.0f);
    file->m_uiFontSize = FontSize - 3;
    file->m_Color = Dim();
    file->m_Overflow = plUiTextOverflow::Ellipsis;

    plUiButton* open = TextButton(listArea, "Open capture\xE2\x80\xA6", "Profiler.open");
    Place(open, 8.0f, fOpenTop + 28.0f, s_fListWidth - 16.0f, 24.0f);
    SetToolTip(board, "Profiler.open", "Shows a saved .plNetCapture: one an instance wrote when it ended, or one saved from this panel.");

    plUiPanel* rule = Panel(root);
    Place(rule, s_fListWidth, 0, 1.0f, vSize.y);
    rule->m_Color = Line();
  }

  const float x0 = s_fListWidth + 1.0f;
  const float fWidth = plMath::Max(200.0f, vSize.x - x0);

  // the toolbar: live, window, conditions, lag spike, disconnect, save
  {
    plUiPanel* toolbar = Panel(root);
    Place(toolbar, x0, 0, fWidth, s_fProfilerToolbarHeight);
    toolbar->m_Color = Surface();
    toolbar->m_bClipChildren = true;

    float x = 8.0f;
    auto addButton = [&](plStringView sLabel, plStringView sAction, bool bOn, plStringView sDisabledBinding, plStringView sToolTip)
    {
      const float fButtonWidth = MeasureText(sLabel, FontSize - 1) + 18.0f;
      plUiButton* button = TextButton(toolbar, sLabel, sAction);
      Place(button, x, 4.0f, fButtonWidth, 22.0f);
      if (bOn)
        button->m_Color = Selection();
      if (!sDisabledBinding.IsEmpty())
        button->m_sDisabledBinding = sDisabledBinding;
      if (!sToolTip.IsEmpty())
        SetToolTip(board, sAction, sToolTip);
      x += fButtonWidth + 4.0f;
    };

    auto addGap = [&]()
    {
      plUiPanel* gap = Panel(toolbar);
      Place(gap, x + 4.0f, 8.0f, 1.0f, 14.0f);
      gap->m_Color = Line();
      x += 13.0f;
    };

    addButton(m_bLive ? "Live" : "Paused", "Profiler.live", m_bLive, "Profiler.NoLive",
      "Live: the instance's capture is fetched once a second. Paused: the view keeps what it shows.");

    for (plUInt32 uiSeconds : s_WindowChoices)
    {
      plStringBuilder sLabel, sAction;
      sLabel.SetFormat("{} s", uiSeconds);
      sAction.SetFormat("Profiler.win.{}", uiSeconds);
      addButton(sLabel, sAction, !m_bHasSelection && m_uiWindowSeconds == uiSeconds, {}, "Shows the capture's last seconds; drag in the timeline to pick another range.");
    }

    addGap();

    for (const Condition& condition : s_Conditions)
    {
      plStringBuilder sAction("Profiler.sim.", condition.m_szPreset);
      addButton(condition.m_szLabel, sAction, false, "Profiler.NoAdmin", "Changes the instance's network conditions (latency, jitter, loss) while it runs.");
    }

    addButton("Lag spike", "Profiler.spike", false, "Profiler.NoAdmin", "Adds 500 ms of delay to everything the instance sends and receives for two seconds.");
    addButton("Disconnect", "Profiler.disconnect", false, "Profiler.NoDisconnect", "Drops the client's connection to its server.");

    addGap();

    addButton("Save capture\xE2\x80\xA6", "Profiler.save", false, "Profiler.NoCapture", "Saves the capture shown as a .plNetCapture with its .json summary next to it.");

    plUiText* reply = Text(toolbar, "", "Profiler.Reply");
    Place(reply, x + 8.0f, 0.0f, plMath::Max(0.0f, fWidth - x - 16.0f), s_fProfilerToolbarHeight);
    reply->m_uiFontSize = FontSize - 2;
    reply->m_Color = Dim();
    reply->m_HAlign = plUiTextHAlign::Right;
    reply->m_Overflow = plUiTextOverflow::Ellipsis;

    plUiPanel* line = Panel(root);
    Place(line, x0, s_fProfilerToolbarHeight, fWidth, 1.0f);
    line->m_Color = Line();
  }

  // the drawing: summary, timeline, legend
  const float fCanvasTop = s_fProfilerToolbarHeight + 1.0f;
  const float fTimelineHeight = plMath::Clamp((vSize.y - fCanvasTop) * 0.35f, 90.0f, 180.0f);
  const float fCanvasHeight = s_fSummaryHeight + fTimelineHeight + s_fLegendHeight;
  {
    m_CanvasRect = plRectFloat(x0, fCanvasTop, fWidth, fCanvasHeight);

    plUiPanel* drawingArea = Panel(root);
    Place(drawingArea, x0, fCanvasTop, fWidth, fCanvasHeight);
    drawingArea->m_Color = plColorGammaUB(0, 0, 0, 0);
    plUiDrawList* drawing = DrawList(drawingArea, "Profiler.Canvas", s_sDrawingEntry.GetView());
    Fill(drawing);
  }

  // the tabs and what they show
  const float fTabsTop = fCanvasTop + fCanvasHeight;
  {
    plUiPanel* tabsArea = Panel(root);
    Place(tabsArea, x0, fTabsTop, fWidth, plEditorUiTabs::Height);
    tabsArea->m_Color = Surface();

    m_pTabs->SetCurrent(static_cast<plUInt32>(m_Tab));
    m_pTabs->Build(tabsArea, fWidth);

    plUiPanel* line = Panel(root);
    Place(line, x0, fTabsTop + plEditorUiTabs::Height, fWidth, 1.0f);
    line->m_Color = Line();
  }

  const float fContentTop = fTabsTop + plEditorUiTabs::Height + 1.0f;
  const float fContentHeight = plMath::Max(40.0f, vSize.y - fContentTop);

  if (m_Tab == Tab::Findings)
  {
    plUiPanel* content = Panel(root);
    Place(content, x0, fContentTop, fWidth, fContentHeight);
    content->m_Color = plColorGammaUB(0, 0, 0, 0);
    content->m_bClipChildren = true;

    plUiItemList* list = List(content, "Profiler.Findings", BuildFindingRowTemplate(fWidth), s_fFindingRowHeight);
    list->m_Color = plColorGammaUB(0, 0, 0, 0);

    plUiText* empty = Text(content, "", "Profiler.FindingsEmpty");
    Place(empty, 14.0f, 10.0f, fWidth - 28.0f, 20.0f);
    empty->m_uiFontSize = FontSize - 1;
    empty->m_Color = Muted();
    empty->m_Overflow = plUiTextOverflow::Ellipsis;
  }
  else
  {
    plUiPanel* search = Panel(root);
    Place(search, x0 + 6.0f, fContentTop + 4.0f, plMath::Min(s_fSearchWidth, fWidth - 12.0f), ControlHeight);
    search->m_Color = plColorGammaUB(0, 0, 0, 0);

    m_pSearch->Build(search, "Filter by name");

    const float fTableTop = fContentTop + ControlHeight + 8.0f;
    plUiPanel* frame = Panel(root);
    Place(frame, x0, fTableTop, fWidth, plMath::Max(40.0f, vSize.y - fTableTop));
    frame->m_Color = plColorGammaUB(0, 0, 0, 0);
    frame->m_bClipChildren = true;
    m_pTable->Build(frame);
  }

  SetDocument(Finish(root));

  RefreshBindings();
  Draw();
}

//////////////////////////////////////////////////////////////////////////
// State

void plNetworkProfilerPanel::RefreshBindings()
{
  using namespace plEditorUi;

  if (!IsReady())
    return;

  plBlackboard& board = GetSurface()->GetBlackboard();
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  // the instances
  {
    plVariantArray rows;
    for (plUInt32 i = 0; i < instances.GetCount(); ++i)
    {
      const plPlayScenarioRunner::Instance& instance = instances[i];

      const double fSent = instance.m_SentBytesPerSecond.IsEmpty() ? 0.0 : static_cast<double>(instance.m_SentBytesPerSecond.PeekBack());

      plStringBuilder sLine;
      if (instance.m_State == plPlayScenarioRunner::State::Running)
        sLine.SetFormat("{} \xC2\xB7 {} up", plPlayScenarioRunner::GetRoleName(instance.m_Launch.m_Role), Analysis::FormatRate(fSent));
      else
        sLine.SetFormat("{} \xC2\xB7 {}", plPlayScenarioRunner::GetRoleName(instance.m_Launch.m_Role), plPlayScenarioRunner::GetStateName(instance.m_State));

      const bool bSelected = m_Source == Source::Instance && i == m_uiSelected;

      plVariantDictionary data;
      data.Insert("Name", instance.m_Launch.m_sInstanceName);
      data.Insert("Line", plString(sLine));
      data.Insert("Fill", plColor(bSelected ? Selection() : plColorGammaUB(0, 0, 0, 0)));
      rows.PushBack(data);
    }
    board.SetEntryValue("Profiler.Rows", rows);

    plStringBuilder sFile;
    if (m_Source == Source::File)
      sFile.Set("Showing ", m_sFile.GetFileNameAndExtension());
    else if (instances.IsEmpty())
      sFile = "No Play Scenario has run";
    board.SetEntryValue("Profiler.FileName", plString(sFile));
  }

  // the toolbar
  {
    const bool bInstance = m_Source == Source::Instance && m_uiSelected < instances.GetCount();
    const bool bRunning = bInstance && instances[m_uiSelected].m_State == plPlayScenarioRunner::State::Running && instances[m_uiSelected].m_uiAdminPort != 0;
    board.SetEntryValue("Profiler.NoAdmin", !bRunning);
    board.SetEntryValue("Profiler.NoDisconnect", !bRunning || instances[m_uiSelected].m_Launch.m_bIsServer);
    board.SetEntryValue("Profiler.NoLive", !bInstance);
    board.SetEntryValue("Profiler.NoCapture", m_Capture.m_Samples.IsEmpty());

    plStringBuilder sReply;
    const plString sSource = GetSourceText();
    if (!m_sLastReply.IsEmpty())
      sReply.SetFormat("{}   \xC2\xB7   {}", m_sLastReply, sSource);
    else
      sReply = sSource;
    board.SetEntryValue("Profiler.Reply", plString(sReply));
  }

  // the findings
  {
    plVariantArray rows;
    for (const Analysis::Finding& finding : m_Analysis.m_Findings)
    {
      plColorGammaUB tone = Accent();
      if (finding.m_Severity == plNetworkFindingSeverity::Problem)
        tone = Danger();
      else if (finding.m_Severity == plNetworkFindingSeverity::Warning)
        tone = Warning();

      plVariantDictionary data;
      data.Insert("Title", finding.m_sTitle);
      data.Insert("Detail", finding.m_sDetail);
      data.Insert("Tone", plColor(tone));
      rows.PushBack(data);
    }
    board.SetEntryValue("Profiler.Findings", rows);

    plStringView sEmpty;
    if (!m_Analysis.m_Findings.IsEmpty())
      sEmpty = "";
    else if (m_Capture.m_Samples.IsEmpty())
      sEmpty = "Nothing to look at yet: start a Play Scenario, select one of its instances or open a capture.";
    else
      sEmpty = "Nothing stands out in this range: no object, type or RPC dominates the traffic, and nothing was lost or held back.";
    board.SetEntryValue("Profiler.FindingsEmpty", plString(sEmpty));
  }

  // the tab counts
  if (m_pTabs != nullptr)
  {
    bool bProblem = false;
    for (const Analysis::Finding& finding : m_Analysis.m_Findings)
      bProblem |= finding.m_Severity == plNetworkFindingSeverity::Problem;

    const plUInt32 counts[] = {
      m_Analysis.m_Findings.GetCount(),
      m_Analysis.m_Objects.GetCount(),
      m_Analysis.m_Components.GetCount(),
      m_Analysis.m_Rpcs.GetCount(),
      m_Analysis.m_Connections.GetCount(),
      m_Analysis.m_Categories.GetCount(),
    };

    plHybridArray<plEditorUiTab, 6> tabs;
    plStringBuilder sCounts;
    for (plUInt32 i = 0; i < static_cast<plUInt32>(Tab::Count); ++i)
    {
      plEditorUiTab& tab = tabs.ExpandAndGetRef();
      tab.m_sLabel = GetTabName(static_cast<Tab>(i));
      if (counts[i] > 0)
      {
        plStringBuilder sCount;
        sCount.SetFormat("{}", counts[i]);
        tab.m_sCount = sCount;
      }
      tab.m_bCountIsProblem = i == 0 && bProblem;
      sCounts.AppendFormat("{}{},", tab.m_sCount, tab.m_bCountIsProblem ? "!" : "");
    }

    if (sCounts != m_sTabCounts)
    {
      m_sTabCounts = sCounts;
      m_pTabs->SetTabs(tabs);
      m_pTabs->SetCurrent(static_cast<plUInt32>(m_Tab));
      m_bBuilt = false; // the tab widths change
    }
  }

  RequestRedraw();
}

plString plNetworkProfilerPanel::GetSourceText() const
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  plStringBuilder s;
  if (m_Source == Source::File)
  {
    s = m_sFile;
  }
  else if (m_Source == Source::Instance && m_uiSelected < instances.GetCount())
  {
    const plPlayScenarioRunner::Instance& instance = instances[m_uiSelected];
    if (HasEnded(instance.m_State))
    {
      if (!m_sFile.IsEmpty())
        s.SetFormat("{} {} \xC2\xB7 its final capture", instance.m_Launch.m_sInstanceName, plPlayScenarioRunner::GetStateName(instance.m_State));
      else
        s.SetFormat("{} {} \xC2\xB7 the last capture fetched", instance.m_Launch.m_sInstanceName, plPlayScenarioRunner::GetStateName(instance.m_State));
    }
    else if (instance.m_State != plPlayScenarioRunner::State::Running)
      s.SetFormat("{} \xC2\xB7 {}", instance.m_Launch.m_sInstanceName, plPlayScenarioRunner::GetStateName(instance.m_State));
    else if (!m_bLive)
      s.SetFormat("{} \xC2\xB7 paused", instance.m_Launch.m_sInstanceName);
    else if (!m_sPullError.IsEmpty())
      s.SetFormat("{} \xC2\xB7 live \xC2\xB7 {}", instance.m_Launch.m_sInstanceName, m_sPullError);
    else
      s.SetFormat("{} \xC2\xB7 live", instance.m_Launch.m_sInstanceName);
  }

  return s;
}

void plNetworkProfilerPanel::GetRange(double& out_fFrom, double& out_fTo) const
{
  out_fFrom = out_fTo = 0.0;

  if (m_bHasSelection)
  {
    out_fFrom = plMath::Min(m_fSelectFrom, m_fSelectTo);
    out_fTo = plMath::Max(m_fSelectFrom, m_fSelectTo);
    return;
  }

  if (m_Capture.m_Samples.IsEmpty())
    return;

  const double fStart = m_Capture.m_Samples.PeekFront().m_fTime;
  const double fEnd = m_Capture.m_Samples.PeekBack().m_fTime;
  if (fEnd - fStart <= static_cast<double>(m_uiWindowSeconds))
    return; // the window holds all of it

  // [from, to) holds the last sample
  out_fTo = fEnd + 0.001;
  out_fFrom = out_fTo - static_cast<double>(m_uiWindowSeconds);
}

void plNetworkProfilerPanel::Analyze()
{
  double fFrom, fTo;
  GetRange(fFrom, fTo);
  m_Analysis.Analyze(m_Capture, fFrom, fTo);

  if (m_iHoverSecond >= static_cast<plInt32>(m_Analysis.m_Seconds.GetCount()))
    m_iHoverSecond = -1;

  if (m_pTable != nullptr)
  {
    // the current row stays on the entry it was on
    m_pAdapter->Rebuild();
    m_pTable->Refresh();

    if (!m_sSelectKey.IsEmpty())
    {
      const plInt32 iRow = m_pAdapter->FindRow(m_sSelectKey);
      if (iRow >= 0)
        m_pTable->SetCurrentCell(static_cast<plUInt32>(iRow), 0);
      m_sSelectKey.Clear();
    }
    else if (m_pTable->GetCurrentRow() >= m_pAdapter->GetRowCount() && m_pAdapter->GetRowCount() > 0)
    {
      m_pTable->SetCurrentCell(m_pAdapter->GetRowCount() - 1, 0);
    }
  }

  RefreshBindings();
  Draw();
}

void plNetworkProfilerPanel::SetTab(Tab tab)
{
  if (tab == m_Tab)
    return;

  m_Tab = tab;
  m_sFilter.Clear();
  if (m_pSearch != nullptr)
    m_pSearch->SetText("");

  m_pAdapter->ResetSort();
  SetTableColumns();
  m_pAdapter->Rebuild();
  if (m_pTable != nullptr)
  {
    m_pTable->Refresh();
    if (m_pAdapter->GetRowCount() > 0)
      m_pTable->SetCurrentCell(0, 0);
  }

  m_bBuilt = false;
  RequestRedraw();
}

void plNetworkProfilerPanel::SelectInstance(plUInt32 uiInstance)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  m_Source = Source::Instance;
  m_uiSelected = uiInstance;
  m_SelectedLaunched = uiInstance < instances.GetCount() ? instances[uiInstance].m_Launched : plTime::MakeZero();
  m_sFile.Clear();
  m_Capture.Clear();
  m_bHasSelection = false;
  m_iHoverSecond = -1;
  m_sPullError.Clear();
  m_sLastReply.Clear();
  m_LastPull = plTime::MakeZero();
  m_pPull.Clear(); // a pull of the instance shown before is dropped when it finishes

  Analyze();
}

void plNetworkProfilerPanel::UpdateSource()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  if (m_Source == Source::File)
    return;

  if (instances.IsEmpty())
  {
    if (m_Source == Source::Instance)
    {
      m_Source = Source::None;
      m_Capture.Clear();
      m_sFile.Clear();
      Analyze();
    }
    return;
  }

  // a new session, or the first one
  if (m_Source == Source::None || m_uiSelected >= instances.GetCount() || instances[m_uiSelected].m_Launched != m_SelectedLaunched)
    SelectInstance(m_Source == Source::None || m_uiSelected >= instances.GetCount() ? 0 : m_uiSelected);

  // an instance that ended wrote its capture when its session ended (it is gone when the instance was killed)
  const plPlayScenarioRunner::Instance& instance = instances[m_uiSelected];
  if (HasEnded(instance.m_State) && !instance.m_sCaptureFile.IsEmpty() && m_sFile != instance.m_sCaptureFile && plOSFile::ExistsFile(instance.m_sCaptureFile))
  {
    m_pPull.Clear();
    LoadFile(instance.m_sCaptureFile);
  }
}

void plNetworkProfilerPanel::Tick()
{
  if (!m_bBuilt)
    return;

  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  if (m_pPull != nullptr && m_pPull->m_bDone)
    FinishPull();

  UpdateSource();

  if (pRunner->GetVersion() != m_uiSeenVersion)
    RequestRedraw();

  if (m_Source == Source::Instance && m_bLive && m_pPull == nullptr && plTime::Now() - m_LastPull >= s_PullInterval)
    StartPull();
}

void plNetworkProfilerPanel::StartPull()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();
  if (m_uiSelected >= instances.GetCount())
    return;

  const plPlayScenarioRunner::Instance& instance = instances[m_uiSelected];
  if (instance.m_State != plPlayScenarioRunner::State::Running || instance.m_uiAdminPort == 0 || pRunner->GetAdminToken().IsEmpty())
    return;

  m_LastPull = plTime::Now();

  plSharedPtr<PullJob> pJob = PL_DEFAULT_NEW(PullJob);
  pJob->m_uiInstance = m_uiSelected;
  pJob->m_Launched = instance.m_Launched;
  pJob->m_uiPort = instance.m_uiAdminPort;
  pJob->m_sToken = pRunner->GetAdminToken();
  pJob->m_sFile = plStringBuilder(pRunner->GetStatusDirectory(), "/", instance.m_Launch.m_sInstanceName, ".live.plNetCapture");
  m_pPull = pJob;

  plSharedPtr<plTask> pTask = PL_DEFAULT_NEW(plDelegateTask<void>, "NetworkProfilerPull", plTaskNesting::Never, [pJob]()
    {
      PullJob& job = *pJob.Borrow();

      plStringBuilder sCommand("net.profile save ", job.m_sFile), sReply;
      if (plPlayScenarioRunner::RunAdminCommand(job.m_uiPort, job.m_sToken, sCommand, sReply).Failed())
      {
        sReply.Trim(" \r\n");
        job.m_sError = sReply.IsEmpty() ? plStringView("the instance did not answer") : sReply.GetView();
      }
      else if (plNetworkProfileCapture::LoadFile(job.m_sFile, job.m_Capture).Failed())
      {
        job.m_sError = "its capture could not be read";
      }

      job.m_bDone.Set(true);
    });

  plTaskSystem::StartSingleTask(pTask, plTaskPriority::LongRunning);
}

void plNetworkProfilerPanel::FinishPull()
{
  plSharedPtr<PullJob> pJob = m_pPull;
  m_pPull.Clear();

  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  // the view moved on while it ran
  if (m_Source != Source::Instance || !m_bLive || pJob->m_uiInstance != m_uiSelected || m_uiSelected >= instances.GetCount() ||
      instances[m_uiSelected].m_Launched != pJob->m_Launched || !m_sFile.IsEmpty())
    return;

  if (!pJob->m_sError.IsEmpty())
  {
    m_sPullError = pJob->m_sError;
    RefreshBindings();
    return;
  }

  m_sPullError.Clear();
  m_Capture = std::move(pJob->m_Capture);
  Analyze();
}

void plNetworkProfilerPanel::LoadFile(plStringView sFile)
{
  plNetworkProfileCapture capture;
  if (plNetworkProfileCapture::LoadFile(sFile, capture).Failed())
  {
    plStringBuilder sError;
    sError.SetFormat("'{}' is not a network capture", sFile);
    m_sLastReply = sError;
    plLog::Warning("Network Profiler: {}", sError);
    RefreshBindings();
    return;
  }

  m_sFile = sFile;
  m_Capture = std::move(capture);
  m_bHasSelection = false;
  m_iHoverSecond = -1;
  m_sPullError.Clear();
  Analyze();
}

void plNetworkProfilerPanel::ShowFinding(plUInt32 uiFinding)
{
  if (uiFinding >= m_Analysis.m_Findings.GetCount())
    return;

  // the analysis that follows replaces the findings
  const Analysis::Finding finding = m_Analysis.m_Findings[uiFinding];

  if (finding.m_fTo > finding.m_fFrom)
  {
    m_bHasSelection = true;
    m_fSelectFrom = finding.m_fFrom;
    m_fSelectTo = finding.m_fTo;
    m_bBuilt = false; // the window buttons
  }

  SetTab(GetTabOf(finding.m_Table));
  m_sFilter.Clear();
  m_sSelectKey = finding.m_sRowKey;
  Analyze();
}

//////////////////////////////////////////////////////////////////////////
// Toolbar

void plNetworkProfilerPanel::RunCommand(plStringView sCommand)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (m_Source != Source::Instance || m_uiSelected >= pRunner->GetInstances().GetCount())
    return;

  plStringBuilder sReply;
  const plResult result = pRunner->SendCommand(m_uiSelected, sCommand, sReply);
  sReply.Trim(" \r\n");
  sReply.ReplaceAll("\n", "  \xC2\xB7  ");

  plStringBuilder sLast;
  sLast.SetFormat("{}: {}", sCommand, sReply.IsEmpty() ? plStringView(result.Succeeded() ? "done" : "failed") : sReply.GetView());
  m_sLastReply = sLast;

  if (result.Failed())
    plLog::Warning("Network Profiler: '{}' on '{}' failed: {}", sCommand, pRunner->GetInstances()[m_uiSelected].m_Launch.m_sInstanceName, sReply);

  RefreshBindings();
}

void plNetworkProfilerPanel::SaveCapture()
{
  if (m_Capture.m_Samples.IsEmpty())
    return;

  plStringBuilder sSuggested;
  if (!m_sFile.IsEmpty())
    sSuggested = m_sFile;
  else
  {
    plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
    const plStringView sName = m_Capture.m_sInstance.IsEmpty() ? plStringView("Capture") : m_Capture.m_sInstance.GetView();
    sSuggested.Set(pRunner->GetStatusDirectory(), "/", sName, ".plNetCapture");
  }

  plStringBuilder sFile = plFileDialog::GetSaveFileName("Save Network Capture", sSuggested, s_szCaptureFilter);
  if (sFile.IsEmpty())
    return;

  if (!sFile.HasExtension("plNetCapture"))
    sFile.ChangeFileExtension("plNetCapture");

  plStringBuilder sReply;
  if (m_Capture.SaveFiles(sFile).Succeeded())
    sReply.SetFormat("Saved {}", sFile.GetFileNameAndExtension());
  else
  {
    sReply.SetFormat("Could not save {}", sFile);
    plLog::Warning("Network Profiler: {}", sReply);
  }

  m_sLastReply = sReply;
  RefreshBindings();
}

void plNetworkProfilerPanel::OpenCapture()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();

  const plString sFile = plFileDialog::GetOpenFileName("Open Network Capture", m_sFile.IsEmpty() ? pRunner->GetStatusDirectory().GetView() : m_sFile.GetView(), s_szCaptureFilter);
  if (sFile.IsEmpty())
    return;

  plNetworkProfileCapture capture;
  if (plNetworkProfileCapture::LoadFile(sFile, capture).Failed())
  {
    plStringBuilder sError;
    sError.SetFormat("'{}' is not a network capture", sFile);
    m_sLastReply = sError;
    RefreshBindings();
    return;
  }

  m_Source = Source::File;
  m_pPull.Clear();
  m_sLastReply.Clear();
  LoadFile(sFile);
  m_bBuilt = false; // the live button
}

//////////////////////////////////////////////////////////////////////////
// Drawing

void plNetworkProfilerPanel::Draw()
{
  using namespace plEditorUi;

  if (!IsReady() || !m_bBuilt)
    return;

  m_Writer.Clear();

  const float fWidth = m_CanvasRect.width;
  const float fTimelineHeight = m_CanvasRect.height - s_fSummaryHeight - s_fLegendHeight;

  DrawSummary(plRectFloat(0, 0, fWidth, s_fSummaryHeight));
  DrawTimeline(plRectFloat(0, s_fSummaryHeight, fWidth, fTimelineHeight));
  DrawLegend(plRectFloat(0, s_fSummaryHeight + fTimelineHeight, fWidth, s_fLegendHeight));

  m_Writer.Publish(GetSurface()->GetBlackboard(), s_sDrawingEntry);
  RequestRedraw();
}

void plNetworkProfilerPanel::DrawSummary(const plRectFloat& area)
{
  using namespace plEditorUi;

  m_Writer.Rect(area, Surface());
  m_Writer.Line(plVec2(area.x, area.y + area.height - 0.5f), plVec2(area.x + area.width, area.y + area.height - 0.5f), Line());

  const Analysis::Summary& summary = m_Analysis.m_Summary;
  const bool bEmpty = m_Capture.m_Samples.IsEmpty();

  struct Tile
  {
    const char* m_szLabel;
    plString m_sValue;
    plColorGammaUB m_Color;
  };

  plStringBuilder sMessages, sRtt, sSkips, sLoss;
  sMessages.SetFormat("{} /s", FormatPerSecond(summary.m_fMessagesPerSecond));
  if (summary.m_fMaxRttMs > 0.0f)
    sRtt.SetFormat("{} \xC2\xB7 max {}", FormatMs(summary.m_fAverageRttMs), FormatMs(summary.m_fMaxRttMs));
  else
    sRtt = "\xE2\x80\x94";
  sSkips.SetFormat("{}", summary.m_uiBudgetSkips);
  if (summary.m_uiPacketsLost > 0)
    sLoss.SetFormat("{} \xC2\xB7 {} packets", FormatPercent(summary.m_fWorstLossShare), summary.m_uiPacketsLost);
  else
    sLoss = "none";

  const Tile tiles[] = {
    {"Sent", Analysis::FormatRate(summary.m_fSentPerSecond), Foreground()},
    {"Received", Analysis::FormatRate(summary.m_fReceivedPerSecond), Foreground()},
    {"Messages", sMessages, Foreground()},
    {"Avg message", Analysis::FormatSize(summary.m_fAverageMessageSize), Foreground()},
    {"Round trip", sRtt, summary.m_fMaxRttMs >= Analysis::RttSpikeMs ? WarningText() : Foreground()},
    {"Worst loss", sLoss, summary.m_fWorstLossShare >= Analysis::LossShare ? DangerText() : Foreground()},
    {"Overhead", FormatPercent(summary.m_fOverheadShare), summary.m_fOverheadShare >= Analysis::OverheadShare ? WarningText() : Foreground()},
    {"Budget holds", sSkips, summary.m_uiBudgetSkips > 0 ? WarningText() : Foreground()},
  };

  const plUInt32 uiTiles = PL_ARRAY_SIZE(tiles);
  const float fTileWidth = (area.width - 8.0f) / uiTiles;

  for (plUInt32 i = 0; i < uiTiles; ++i)
  {
    const float x = area.x + 8.0f + i * fTileWidth;
    if (i > 0)
      m_Writer.Line(plVec2(x - 6.0f, area.y + 9.0f), plVec2(x - 6.0f, area.y + area.height - 9.0f), Line());

    m_Writer.Text(plRectFloat(x, area.y + 5.0f, fTileWidth - 12.0f, 14.0f), tiles[i].m_szLabel, Dim(), MinFontSize);
    m_Writer.Text(plRectFloat(x, area.y + 20.0f, fTileWidth - 12.0f, 18.0f), bEmpty ? plStringView("\xE2\x80\x94") : tiles[i].m_sValue.GetView(), bEmpty ? Dim() : tiles[i].m_Color, FontSize);
  }
}

void plNetworkProfilerPanel::DrawTimeline(const plRectFloat& area)
{
  using namespace plEditorUi;

  const auto& seconds = m_Analysis.m_Seconds;

  const plRectFloat plot(area.x + s_fAxisWidth, area.y + 10.0f, plMath::Max(40.0f, area.width - s_fAxisWidth - s_fRttAxisWidth), plMath::Max(30.0f, area.height - 30.0f));
  m_PlotRect = plot;

  m_Writer.Rect(plRectFloat(plot.x - 2.0f, plot.y - 2.0f, plot.width + 4.0f, plot.height + 4.0f), Field(), 3.0f);

  if (seconds.IsEmpty())
  {
    plStringView sText;
    if (m_Source == Source::None)
      sText = "No Play Scenario has run yet. Start one from the menu next to Play, or open a saved capture.";
    else if (m_Source == Source::Instance && !m_bLive)
      sText = "Paused before the first capture arrived. Press Live to fetch it.";
    else if (m_Source == Source::Instance)
      sText = "Waiting for the instance's first capture\xE2\x80\xA6";
    else
      sText = "The capture holds no traffic.";

    m_Writer.Text(plot, sText, Muted(), FontSize - 1, plUiTextHAlign::Center);
    return;
  }

  double fStart, fEnd;
  GetTimelineSpan(fStart, fEnd);
  const double fSpan = fEnd - fStart;
  auto toX = [&](double t)
  { return plot.x + static_cast<float>((t - fStart) / fSpan) * plot.width; };

  // the scale: the busiest second either way
  plUInt32 uiMax = 1;
  float fMaxRtt = 0.0f;
  for (const Analysis::Second& second : seconds)
  {
    plUInt32 uiSent = 0, uiReceived = 0;
    for (plUInt32 c = 0; c < plNetworkTrafficCategory::Count; ++c)
    {
      uiSent += second.m_Sent[c];
      uiReceived += second.m_Received[c];
    }
    uiMax = plMath::Max(uiMax, plMath::Max(uiSent, uiReceived));
    fMaxRtt = plMath::Max(fMaxRtt, second.m_fMaxRttMs);
  }

  const float fHalf = plot.height * 0.5f;
  const float fMid = plot.y + fHalf;

  // the axis and its labels
  m_Writer.Line(plVec2(plot.x, fMid), plVec2(plot.x + plot.width, fMid), Border());
  m_Writer.Line(plVec2(plot.x, plot.y + fHalf * 0.5f), plVec2(plot.x + plot.width, plot.y + fHalf * 0.5f), Line(), 1.0f, 3.0f, 3.0f);
  m_Writer.Line(plVec2(plot.x, fMid + fHalf * 0.5f), plVec2(plot.x + plot.width, fMid + fHalf * 0.5f), Line(), 1.0f, 3.0f, 3.0f);

  const plString sScale = Analysis::FormatRate(uiMax);
  m_Writer.Text(plRectFloat(area.x, plot.y - 2.0f, s_fAxisWidth - 6.0f, 12.0f), sScale, Dim(), MinFontSize, plUiTextHAlign::Right);
  m_Writer.Text(plRectFloat(area.x, plot.y + 10.0f, s_fAxisWidth - 6.0f, 12.0f), "sent \xE2\x86\x91", Muted(), MinFontSize, plUiTextHAlign::Right);
  m_Writer.Text(plRectFloat(area.x, plot.y + plot.height - 22.0f, s_fAxisWidth - 6.0f, 12.0f), "received \xE2\x86\x93", Muted(), MinFontSize, plUiTextHAlign::Right);
  m_Writer.Text(plRectFloat(area.x, plot.y + plot.height - 10.0f, s_fAxisWidth - 6.0f, 12.0f), sScale, Dim(), MinFontSize, plUiTextHAlign::Right);

  // the bars, stacked by category
  const float fColumn = plot.width / static_cast<float>(fSpan);
  const float fBar = fColumn > 6.0f ? fColumn * 0.75f : plMath::Max(1.0f, fColumn - 1.0f);
  for (plUInt32 i = 0; i < seconds.GetCount(); ++i)
  {
    const Analysis::Second& second = seconds[i];
    const float x = toX(second.m_fStart) + (fColumn - fBar) * 0.5f;

    float fUp = fMid, fDown = fMid;
    for (plUInt32 c = 0; c < plNetworkTrafficCategory::Count; ++c)
    {
      const plColorGammaUB color = CategoryColor(c);
      if (second.m_Sent[c] > 0)
      {
        const float h = fHalf * static_cast<float>(second.m_Sent[c]) / static_cast<float>(uiMax);
        m_Writer.Rect(plRectFloat(x, fUp - h, fBar, h), color);
        fUp -= h;
      }
      if (second.m_Received[c] > 0)
      {
        const float h = fHalf * static_cast<float>(second.m_Received[c]) / static_cast<float>(uiMax);
        m_Writer.Rect(plRectFloat(x, fDown, fBar, h), WithAlpha(color, 170));
        fDown += h;
      }
    }

    // where the budget held updates back, and where packets were lost
    if (second.m_uiBudgetSkips > 0)
      m_Writer.Rect(plRectFloat(x, plot.y - 8.0f, fBar, 4.0f), Warning());
    if (second.m_uiPacketsLost > 0)
      m_Writer.Rect(plRectFloat(x, plot.y + plot.height + 3.0f, fBar, 4.0f), Danger());
  }

  // the worst round trip, on its own scale at the right
  if (fMaxRtt > 0.0f)
  {
    const float fRttScale = plMath::Max(fMaxRtt * 1.15f, 50.0f);
    plHybridArray<plVec2, 64> points;
    for (const Analysis::Second& second : seconds)
    {
      if (second.m_fMaxRttMs <= 0.0f)
        continue;
      points.PushBack(plVec2(toX(second.m_fStart + 0.5), plot.y + plot.height * (1.0f - second.m_fMaxRttMs / fRttScale)));
    }

    if (points.GetCount() >= 2)
      m_Writer.Polyline(points, WithAlpha(Foreground(), 220), 1.5f);
    else if (points.GetCount() == 1)
      m_Writer.Circle(points[0], 2.5f, Foreground());

    m_Writer.Text(plRectFloat(plot.x + plot.width + 6.0f, plot.y - 2.0f, s_fRttAxisWidth - 8.0f, 12.0f), FormatMs(fRttScale), Dim(), MinFontSize);
    m_Writer.Text(plRectFloat(plot.x + plot.width + 6.0f, plot.y + 10.0f, s_fRttAxisWidth - 8.0f, 12.0f), "RTT", Muted(), MinFontSize);
  }

  // the range shown: everything outside it is dimmed
  {
    double fFrom, fTo;
    GetRange(fFrom, fTo);
    if (fTo > fFrom)
    {
      const float xFrom = plMath::Clamp(toX(fFrom), plot.x, plot.x + plot.width);
      const float xTo = plMath::Clamp(toX(fTo), plot.x, plot.x + plot.width);
      const plColorGammaUB dim = WithAlpha(Background(), 170);
      if (xFrom > plot.x)
        m_Writer.Rect(plRectFloat(plot.x, plot.y, xFrom - plot.x, plot.height), dim);
      if (xTo < plot.x + plot.width)
        m_Writer.Rect(plRectFloat(xTo, plot.y, plot.x + plot.width - xTo, plot.height), dim);

      m_Writer.Line(plVec2(xFrom, plot.y), plVec2(xFrom, plot.y + plot.height), Accent());
      m_Writer.Line(plVec2(xTo, plot.y), plVec2(xTo, plot.y + plot.height), Accent());
    }
  }

  // the time: a tick at every round step the capture covers, at most about eight of them
  {
    const double steps[] = {1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0, 1800.0, 3600.0};
    double fStep = steps[PL_ARRAY_SIZE(steps) - 1];
    for (double f : steps)
    {
      if (fSpan / f <= 8.0 && plot.width / static_cast<float>(fSpan / f) >= 50.0f)
      {
        fStep = f;
        break;
      }
    }

    for (double t = plMath::Ceil(seconds[0].m_fStart / fStep) * fStep; t <= fEnd + 0.001; t += fStep)
    {
      const float x = toX(t);
      m_Writer.Line(plVec2(x, plot.y + plot.height), plVec2(x, plot.y + plot.height + 4.0f), Border());

      plUiTextHAlign::Enum align = plUiTextHAlign::Center;
      if (x - 30.0f < plot.x)
        align = plUiTextHAlign::Left;
      else if (x + 30.0f > plot.x + plot.width)
        align = plUiTextHAlign::Right;
      const float fLabelX = plMath::Clamp(x - 30.0f, plot.x, plot.x + plot.width - 60.0f);
      m_Writer.Text(plRectFloat(fLabelX, plot.y + plot.height + 8.0f, 60.0f, 12.0f), Analysis::FormatTime(t), Dim(), MinFontSize, align);
    }
  }

  // the second under the pointer
  if (m_iHoverSecond >= 0 && m_iHoverSecond < static_cast<plInt32>(seconds.GetCount()) && m_fDragStart < 0.0)
  {
    const Analysis::Second& second = seconds[m_iHoverSecond];
    const float x = toX(second.m_fStart);
    m_Writer.Rect(plRectFloat(x, plot.y, fColumn, plot.height), plColorGammaUB(255, 255, 255, 28));

    plUInt32 uiSent = 0, uiReceived = 0;
    plHybridArray<plUInt32, plNetworkTrafficCategory::Count> categories;
    for (plUInt32 c = 0; c < plNetworkTrafficCategory::Count; ++c)
    {
      uiSent += second.m_Sent[c];
      uiReceived += second.m_Received[c];
      if (second.m_Sent[c] + second.m_Received[c] > 0)
        categories.PushBack(c);
    }
    categories.Sort([&](plUInt32 a, plUInt32 b)
      { return second.m_Sent[a] + second.m_Received[a] > second.m_Sent[b] + second.m_Received[b]; });
    if (categories.GetCount() > 4)
      categories.SetCount(4);

    plHybridArray<plString, 8> lines;
    {
      plStringBuilder s;
      s.SetFormat("{} \xE2\x80\x93 {}", Analysis::FormatTime(second.m_fStart), Analysis::FormatTime(second.m_fStart + 1.0));
      lines.PushBack(s);
      s.SetFormat("sent {}  \xC2\xB7  received {}", Analysis::FormatRate(uiSent), Analysis::FormatRate(uiReceived));
      lines.PushBack(s);
      if (second.m_fMaxRttMs > 0.0f)
      {
        s.SetFormat("round trip up to {}", FormatMs(second.m_fMaxRttMs));
        lines.PushBack(s);
      }
      if (second.m_uiPacketsLost > 0)
      {
        s.SetFormat("{} packets lost", second.m_uiPacketsLost);
        lines.PushBack(s);
      }
      if (second.m_uiBudgetSkips > 0)
      {
        s.SetFormat("{} updates held back by the budget", second.m_uiBudgetSkips);
        lines.PushBack(s);
      }
    }

    constexpr float fLine = 15.0f;
    const float fBoxWidth = 230.0f;
    const float fBoxHeight = 8.0f + (lines.GetCount() + categories.GetCount()) * fLine + 6.0f;
    float fBoxX = x + fColumn + 8.0f;
    if (fBoxX + fBoxWidth > area.x + area.width - 4.0f)
      fBoxX = x - fBoxWidth - 8.0f;
    const float fBoxY = plot.y + 2.0f;

    const plRectFloat box(fBoxX, fBoxY, fBoxWidth, fBoxHeight);
    m_Writer.Rect(box, Raised(), 4.0f);
    m_Writer.RectOutline(box, Border(), 1.0f, 4.0f);

    float y = fBoxY + 6.0f;
    for (plUInt32 i = 0; i < lines.GetCount(); ++i)
    {
      m_Writer.Text(plRectFloat(fBoxX + 10.0f, y, fBoxWidth - 20.0f, fLine), lines[i], i == 0 ? Foreground() : Muted(), FontSize - 2);
      y += fLine;
    }
    for (plUInt32 c : categories)
    {
      plStringBuilder s;
      s.SetFormat("{}  {}", plNetworkTrafficCategory::GetName(static_cast<plNetworkTrafficCategory::Enum>(c)), Analysis::FormatSize(second.m_Sent[c] + second.m_Received[c]));
      m_Writer.Rect(plRectFloat(fBoxX + 10.0f, y + 4.0f, 7.0f, 7.0f), CategoryColor(c), 1.5f);
      m_Writer.Text(plRectFloat(fBoxX + 22.0f, y, fBoxWidth - 32.0f, fLine), s, Muted(), FontSize - 2);
      y += fLine;
    }
  }
}

void plNetworkProfilerPanel::DrawLegend(const plRectFloat& area)
{
  using namespace plEditorUi;

  if (m_Analysis.m_Seconds.IsEmpty())
    return;

  // the categories that carried traffic
  bool bUsed[plNetworkTrafficCategory::Count] = {};
  bool bRtt = false, bSkips = false, bLoss = false;
  for (const Analysis::Second& second : m_Analysis.m_Seconds)
  {
    for (plUInt32 c = 0; c < plNetworkTrafficCategory::Count; ++c)
      bUsed[c] |= second.m_Sent[c] + second.m_Received[c] > 0;
    bRtt |= second.m_fMaxRttMs > 0.0f;
    bSkips |= second.m_uiBudgetSkips > 0;
    bLoss |= second.m_uiPacketsLost > 0;
  }

  // the range, at the right
  plStringBuilder sRange;
  {
    double fFrom, fTo;
    GetRange(fFrom, fTo);
    if (m_bHasSelection)
      sRange.SetFormat("Selected {} \xE2\x80\x93 {}  \xC2\xB7  double-click clears", Analysis::FormatTime(fFrom), Analysis::FormatTime(fTo));
    else if (fTo > fFrom)
      sRange.SetFormat("Last {} s  \xC2\xB7  drag to select a range", m_uiWindowSeconds);
    else
      sRange.SetFormat("Whole capture ({})  \xC2\xB7  drag to select a range", Analysis::FormatTime(m_Analysis.m_fCaptureEnd - m_Analysis.m_fCaptureStart));
  }
  const float fRangeWidth = MeasureText(sRange, MinFontSize) + 8.0f;
  m_Writer.Text(plRectFloat(area.x + area.width - fRangeWidth - 8.0f, area.y, fRangeWidth, area.height), sRange, Dim(), MinFontSize, plUiTextHAlign::Right);

  const float fRight = area.x + area.width - fRangeWidth - 16.0f;
  float x = area.x + s_fAxisWidth;
  const float fMid = area.y + area.height * 0.5f;

  auto addItem = [&](plStringView sLabel, const plColorGammaUB& color, bool bLine)
  {
    const float fLabel = MeasureText(sLabel, MinFontSize);
    if (x + 14.0f + fLabel > fRight)
      return;

    if (bLine)
      m_Writer.Line(plVec2(x, fMid), plVec2(x + 10.0f, fMid), color, 1.5f);
    else
      m_Writer.Rect(plRectFloat(x + 1.0f, fMid - 4.0f, 8.0f, 8.0f), color, 1.5f);

    m_Writer.Text(plRectFloat(x + 14.0f, area.y, fLabel + 4.0f, area.height), sLabel, Muted(), MinFontSize);
    x += 14.0f + fLabel + 12.0f;
  };

  for (plUInt32 c = 0; c < plNetworkTrafficCategory::Count; ++c)
  {
    if (bUsed[c])
      addItem(plNetworkTrafficCategory::GetName(static_cast<plNetworkTrafficCategory::Enum>(c)), CategoryColor(c), false);
  }
  if (bRtt)
    addItem("round trip", Foreground(), true);
  if (bSkips)
    addItem("budget held back", Warning(), false);
  if (bLoss)
    addItem("packets lost", Danger(), false);
}

void plNetworkProfilerPanel::GetTimelineSpan(double& out_fStart, double& out_fEnd) const
{
  const auto& seconds = m_Analysis.m_Seconds;
  if (seconds.IsEmpty())
  {
    out_fStart = 0.0;
    out_fEnd = s_fTimelineSeconds;
    return;
  }

  out_fEnd = seconds.PeekBack().m_fStart + 1.0;
  out_fStart = plMath::Min(seconds[0].m_fStart, out_fEnd - s_fTimelineSeconds);
}

double plNetworkProfilerPanel::TimeAt(float x) const
{
  const auto& seconds = m_Analysis.m_Seconds;
  if (seconds.IsEmpty() || m_PlotRect.width <= 0.0f)
    return 0.0;

  double fStart, fEnd;
  GetTimelineSpan(fStart, fEnd);
  const double f = plMath::Clamp(static_cast<double>((x - m_PlotRect.x) / m_PlotRect.width), 0.0, 1.0);
  return plMath::Clamp(fStart + f * (fEnd - fStart), seconds[0].m_fStart, fEnd);
}

plInt32 plNetworkProfilerPanel::SecondAt(float x) const
{
  const auto& seconds = m_Analysis.m_Seconds;
  if (seconds.IsEmpty() || m_PlotRect.width <= 0.0f || x < m_PlotRect.x || x >= m_PlotRect.x + m_PlotRect.width)
    return -1;

  // the empty part of the timeline before the capture began has no second
  double fStart, fEnd;
  GetTimelineSpan(fStart, fEnd);
  const double t = fStart + static_cast<double>((x - m_PlotRect.x) / m_PlotRect.width) * (fEnd - fStart);
  if (t < seconds[0].m_fStart)
    return -1;

  const plInt32 iSecond = static_cast<plInt32>(plMath::Floor(t - seconds[0].m_fStart));
  return plMath::Clamp<plInt32>(iSecond, 0, static_cast<plInt32>(seconds.GetCount()) - 1);
}

//////////////////////////////////////////////////////////////////////////
// Input

void plNetworkProfilerPanel::OnPointer(const plEditorUiPointerEvent& event)
{
  if (!m_bBuilt)
    return;

  const plVec2 vOrigin(m_CanvasRect.x, m_CanvasRect.y);
  const plVec2 vPos = event.m_vPosition - vOrigin;
  const bool bInPlot = m_PlotRect.Contains(vPos);

  switch (event.m_Type)
  {
    case plEditorUiPointerEvent::Type::Move:
    {
      const plInt32 iHover = bInPlot ? SecondAt(vPos.x) : -1;
      if (iHover != m_iHoverSecond)
      {
        m_iHoverSecond = iHover;
        Draw();
      }
      break;
    }

    case plEditorUiPointerEvent::Type::DragStart:
    case plEditorUiPointerEvent::Type::DragMove:
    {
      if (event.m_Type == plEditorUiPointerEvent::Type::DragStart)
      {
        if (event.m_Button != plEditorUiPointerEvent::Button::Left || m_Analysis.m_Seconds.IsEmpty() || !m_PlotRect.Contains(event.m_vDragStartPosition - vOrigin))
          break;

        m_fDragStart = TimeAt(event.m_vDragStartPosition.x - vOrigin.x);
      }

      if (m_fDragStart < 0.0)
        break;

      // whole seconds
      const double fTime = TimeAt(vPos.x);
      m_bHasSelection = true;
      m_fSelectFrom = plMath::Floor(plMath::Min(m_fDragStart, fTime));
      m_fSelectTo = plMath::Ceil(plMath::Max(m_fDragStart, fTime));
      if (m_fSelectTo <= m_fSelectFrom)
        m_fSelectTo = m_fSelectFrom + 1.0;
      m_iHoverSecond = -1;
      Draw();
      break;
    }

    case plEditorUiPointerEvent::Type::Drop:
    case plEditorUiPointerEvent::Type::DragCancel:
    {
      if (m_fDragStart < 0.0)
        break;

      m_fDragStart = -1.0;
      m_bBuilt = false; // the window buttons
      Analyze();
      break;
    }

    case plEditorUiPointerEvent::Type::DoubleClick:
    {
      if (!bInPlot || !m_bHasSelection)
        break;

      m_bHasSelection = false;
      m_bBuilt = false;
      Analyze();
      break;
    }

    default:
      break;
  }
}

void plNetworkProfilerPanel::OnPointerLeft()
{
  if (m_iHoverSecond >= 0)
  {
    m_iHoverSecond = -1;
    Draw();
  }
}

void plNetworkProfilerPanel::OnTableEvent(const plEditorUiTableEvent& e)
{
  if (e.m_Type == plEditorUiTableEvent::Type::LayoutChanged)
  {
    m_bBuilt = false;
    RequestRedraw();
  }
}

void plNetworkProfilerPanel::OnSearchEvent(const plEditorUiSearchFieldEvent& e)
{
  if (e.m_Type != plEditorUiSearchFieldEvent::Type::TextChanged)
    return;

  m_sFilter = m_pSearch->GetText();
  m_pAdapter->Rebuild();
  m_pTable->Refresh();
  RequestRedraw();
}

void plNetworkProfilerPanel::OnTabChanged(plUInt32 uiTab)
{
  if (uiTab < static_cast<plUInt32>(Tab::Count))
    SetTab(static_cast<Tab>(uiTab));
}

void plNetworkProfilerPanel::OnUiUpdate()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr || !IsReady())
    return;

  if (!m_bBuilt && m_vBuiltSize.IsZero())
  {
    // the first time: follow the running session, if there is one
    m_uiSeenVersion = pRunner->GetVersion();
    UpdateSource();
    RefreshBindings();
  }

  if (pRunner->GetVersion() != m_uiSeenVersion)
  {
    m_uiSeenVersion = pRunner->GetVersion();
    UpdateSource();
    RefreshBindings();
  }

  if (!m_bBuilt || GetSurface()->GetLogicalSize() != m_vBuiltSize)
    BuildDocument();
}

void plNetworkProfilerPanel::OnUiEvent(const plMsgUiEvent& event)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  const plStringView sId = event.m_sIdentifier.GetView();
  if (sId == "Profiler.select" && event.m_iItemIndex >= 0)
  {
    SelectInstance(static_cast<plUInt32>(event.m_iItemIndex));
    UpdateSource();
    m_bBuilt = false; // the live button
  }
  else if (sId == "Profiler.show" && event.m_iItemIndex >= 0)
  {
    ShowFinding(static_cast<plUInt32>(event.m_iItemIndex));
  }
  else if (sId == "Profiler.live")
  {
    m_bLive = !m_bLive;
    m_LastPull = plTime::MakeZero();
    m_bBuilt = false;
    RefreshBindings();
  }
  else if (sId.StartsWith("Profiler.win."))
  {
    plUInt32 uiSeconds = 0;
    if (plConversionUtils::StringToUInt(plStringView(sId.GetStartPointer() + 13, sId.GetEndPointer()), uiSeconds).Succeeded() && uiSeconds > 0)
    {
      m_uiWindowSeconds = uiSeconds;
      m_bHasSelection = false;
      m_bBuilt = false;
      Analyze();
    }
  }
  else if (sId.StartsWith("Profiler.sim."))
  {
    plStringBuilder sCommand("net.sim ", plStringView(sId.GetStartPointer() + 13, sId.GetEndPointer()));
    RunCommand(sCommand);
  }
  else if (sId == "Profiler.spike")
  {
    RunCommand("net.spike 500 2");
  }
  else if (sId == "Profiler.disconnect")
  {
    RunCommand("net.disconnect");
  }
  else if (sId == "Profiler.save")
  {
    SaveCapture();
  }
  else if (sId == "Profiler.open")
  {
    OpenCapture();
  }
}
