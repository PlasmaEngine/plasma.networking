#include <EditorPluginNetworking/EditorPluginNetworkingPCH.h>

#include <EditorPluginNetworking/PlayScenario/NetworkProfilerPanel.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioRunner.h>
#include <EditorUi/Surface.h>
#include <EditorUi/Widgets.h>
#include <GameUiPlugin/Elements/UiElements.h>
#include <GuiFoundation/EngineUi/ApplicationPanels.h>

namespace
{
  constexpr float s_fListWidth = 190.0f;
  constexpr float s_fToolbarHeight = 30.0f;
  constexpr float s_fRowHeight = 34.0f;
  constexpr float s_fPad = 10.0f;

  const plHashedString s_sDrawingEntry = plMakeHashedString("Profiler.Drawing");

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

  plColorGammaUB SentColor() { return plEditorUi::Accent(); }
  plColorGammaUB ReceivedColor() { return plColorGammaUB(232, 168, 72); }

  void FormatRate(double fBytesPerSecond, plStringBuilder& out_sText)
  {
    if (fBytesPerSecond >= 1024.0 * 1024.0)
      out_sText.SetFormat("{} MB/s", plArgF(fBytesPerSecond / (1024.0 * 1024.0), 2));
    else if (fBytesPerSecond >= 1024.0)
      out_sText.SetFormat("{} kB/s", plArgF(fBytesPerSecond / 1024.0, 1));
    else
      out_sText.SetFormat("{} B/s", plArgF(fBytesPerSecond, 0));
  }

  plStringView RoleName(plPlayScenarioRole::Enum role)
  {
    switch (role)
    {
      case plPlayScenarioRole::DedicatedServer:
        return "dedicated server";
      case plPlayScenarioRole::ListenServer:
        return "listen server";
      case plPlayScenarioRole::HeadlessClient:
        return "headless client";
      default:
        return "client";
    }
  }
} // namespace

plNetworkProfilerPanel::plNetworkProfilerPanel()
  : plEditorUiContent("NetworkProfiler")
{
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

plUiDocumentResourceHandle plNetworkProfilerPanel::BuildRowTemplate()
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

void plNetworkProfilerPanel::BuildDocument()
{
  using namespace plEditorUi;

  m_bBuilt = true;

  plUiPanel* root = Panel();
  root->m_Color = Background();

  // the instances
  plUiPanel* listArea = Panel(root);
  listArea->m_vAnchorMax.x = 0;
  listArea->m_vOffsets = plVec4(0, 0, s_fListWidth, 0);
  listArea->m_Color = Surface();

  plUiItemList* list = List(listArea, "Profiler.Rows", BuildRowTemplate(), s_fRowHeight);
  list->m_Color = plColorGammaUB(0, 0, 0, 0);

  plUiPanel* rule = Panel(root);
  rule->m_vAnchorMax.x = 0;
  rule->m_vOffsets = plVec4(s_fListWidth, 0, 1, 0);
  rule->m_Color = Line();

  // conditions, lag spike, disconnect
  plUiPanel* toolbar = Panel(root);
  toolbar->m_vAnchorMax.y = 0;
  toolbar->m_vOffsets = plVec4(s_fListWidth + 1, 0, -(s_fListWidth + 1), s_fToolbarHeight);
  toolbar->m_Color = Surface();

  float x = 8.0f;
  plUiText* label = Text(toolbar, "Conditions");
  label->m_vAnchorMin = label->m_vAnchorMax = plVec2(0, 0);
  label->m_vOffsets = plVec4(x, 0, 70, s_fToolbarHeight);
  label->m_uiFontSize = FontSize - 2;
  label->m_Color = Muted();
  x += 72.0f;

  for (const Condition& condition : s_Conditions)
  {
    const float fWidth = MeasureText(condition.m_szLabel, FontSize - 1) + 18.0f;
    plStringBuilder sAction("Profiler.sim.", condition.m_szPreset);
    plUiButton* button = TextButton(toolbar, condition.m_szLabel, sAction);
    button->m_vAnchorMin = button->m_vAnchorMax = plVec2(0, 0);
    button->m_vOffsets = plVec4(x, 4, fWidth, 22);
    button->m_sDisabledBinding = "Profiler.NoAdmin";
    x += fWidth + 4.0f;
  }

  x += 12.0f;
  {
    plUiButton* spike = TextButton(toolbar, "Lag spike", "Profiler.spike");
    const float fWidth = MeasureText("Lag spike", FontSize - 1) + 18.0f;
    spike->m_vAnchorMin = spike->m_vAnchorMax = plVec2(0, 0);
    spike->m_vOffsets = plVec4(x, 4, fWidth, 22);
    spike->m_sDisabledBinding = "Profiler.NoAdmin";
    SetToolTip(GetSurface()->GetBlackboard(), "Profiler.spike", "Adds 500 ms of delay to everything the instance sends and receives for two seconds.");
    x += fWidth + 4.0f;
  }
  {
    plUiButton* disconnect = TextButton(toolbar, "Disconnect", "Profiler.disconnect");
    const float fWidth = MeasureText("Disconnect", FontSize - 1) + 18.0f;
    disconnect->m_vAnchorMin = disconnect->m_vAnchorMax = plVec2(0, 0);
    disconnect->m_vOffsets = plVec4(x, 4, fWidth, 22);
    disconnect->m_sDisabledBinding = "Profiler.NoDisconnect";
  }

  // the drawing: rates over time and the top senders
  plUiPanel* drawingArea = Panel(root);
  Fill(drawingArea, plVec4(s_fListWidth + 1, s_fToolbarHeight + 1, 0, 0));
  drawingArea->m_Color = plColorGammaUB(0, 0, 0, 0);
  plUiDrawList* drawing = DrawList(drawingArea, "Profiler.Canvas", s_sDrawingEntry.GetView());
  Fill(drawing);

  SetDocument(Finish(root));
  Refresh();
}

void plNetworkProfilerPanel::Refresh()
{
  using namespace plEditorUi;

  plBlackboard& board = GetSurface()->GetBlackboard();
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  if (m_uiSelected >= instances.GetCount())
    m_uiSelected = 0;

  plVariantArray rows;
  for (plUInt32 i = 0; i < instances.GetCount(); ++i)
  {
    const plPlayScenarioRunner::Instance& instance = instances[i];

    double fSent = 0.0;
    if (!instance.m_SentBytesPerSecond.IsEmpty())
      fSent = instance.m_SentBytesPerSecond.PeekBack();

    plStringBuilder sRate, sLine;
    FormatRate(fSent, sRate);
    sLine.SetFormat("{} \xC2\xB7 {} \xC2\xB7 {} up", RoleName(instance.m_Launch.m_Role), plPlayScenarioRunner::GetStateName(instance.m_State), sRate);

    plVariantDictionary data;
    data.Insert("Name", instance.m_Launch.m_sInstanceName);
    data.Insert("Line", plString(sLine));
    data.Insert("Fill", plColor(i == m_uiSelected ? Selection() : plColorGammaUB(0, 0, 0, 0)));
    rows.PushBack(data);
  }
  board.SetEntryValue("Profiler.Rows", rows);

  const bool bRunning = m_uiSelected < instances.GetCount() && instances[m_uiSelected].m_State == plPlayScenarioRunner::State::Running &&
                        instances[m_uiSelected].m_uiAdminPort != 0;
  board.SetEntryValue("Profiler.NoAdmin", !bRunning);
  board.SetEntryValue("Profiler.NoDisconnect", !bRunning || instances[m_uiSelected].m_Launch.m_bIsServer);

  Draw();
}

void plNetworkProfilerPanel::Draw()
{
  using namespace plEditorUi;

  m_Writer.Clear();

  const plVec2 surface = GetSurface()->GetLogicalSize();
  m_vDrawnSize = surface;
  const float fWidth = plMath::Max(surface.x - s_fListWidth - 1.0f, 100.0f);
  const float fHeight = plMath::Max(surface.y - s_fToolbarHeight - 1.0f, 100.0f);

  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();

  if (instances.IsEmpty())
  {
    m_Writer.Text(plRectFloat(s_fPad, s_fPad, fWidth - 2 * s_fPad, 20), "No Play Scenario has run yet. Start one from the menu next to Play: each instance's traffic shows here.", Muted(), FontSize - 1);
    m_Writer.Publish(GetSurface()->GetBlackboard(), s_sDrawingEntry);
    return;
  }

  const plPlayScenarioRunner::Instance& instance = instances[plMath::Min<plUInt32>(m_uiSelected, instances.GetCount() - 1)];

  // the header: the latest second's rates and the session's totals
  {
    const double fSent = instance.m_SentBytesPerSecond.IsEmpty() ? 0.0 : static_cast<double>(instance.m_SentBytesPerSecond.PeekBack());
    const double fReceived = instance.m_ReceivedBytesPerSecond.IsEmpty() ? 0.0 : static_cast<double>(instance.m_ReceivedBytesPerSecond.PeekBack());

    plStringBuilder sSent, sReceived, sHeader;
    FormatRate(fSent, sSent);
    FormatRate(fReceived, sReceived);
    sHeader.SetFormat("{}  \xC2\xB7  sent {}  \xC2\xB7  received {}  \xC2\xB7  transport overhead {}%  \xC2\xB7  {} held back by the budget  \xC2\xB7  {} packets lost",
      instance.m_Launch.m_sInstanceName, sSent, sReceived, plArgF(instance.m_fOverheadShare * 100.0, 0), instance.m_uiBudgetSkips, instance.m_uiPacketsLost);
    m_Writer.Text(plRectFloat(s_fPad, 6, fWidth - 2 * s_fPad, 16), sHeader, Foreground(), FontSize - 1);

    if (!m_sLastReply.IsEmpty())
      m_Writer.Text(plRectFloat(s_fPad, 22, fWidth - 2 * s_fPad, 14), m_sLastReply, Muted(), FontSize - 3);
  }

  // bytes per second over the last minute, sent and received
  const plRectFloat plot(s_fPad + 44.0f, 44.0f, fWidth - 2 * s_fPad - 44.0f, plMath::Max(60.0f, fHeight * 0.45f));
  {
    m_Writer.Rect(plRectFloat(plot.x - 4, plot.y - 4, plot.width + 8, plot.height + 8), Field(), 3.0f);

    plUInt32 uiMax = 1;
    for (plUInt32 v : instance.m_SentBytesPerSecond)
      uiMax = plMath::Max(uiMax, v);
    for (plUInt32 v : instance.m_ReceivedBytesPerSecond)
      uiMax = plMath::Max(uiMax, v);

    for (plUInt32 i = 0; i <= 4; ++i)
    {
      const float y = plot.y + plot.height * (1.0f - i / 4.0f);
      m_Writer.Line(plVec2(plot.x, y), plVec2(plot.x + plot.width, y), Line());

      plStringBuilder sLabel;
      FormatRate(uiMax * (i / 4.0), sLabel);
      m_Writer.Text(plRectFloat(s_fPad - 4, y - 6, 44, 12), sLabel, Dim(), MinFontSize, plUiTextHAlign::Right, plUiTextVAlign::Center, true);
    }

    constexpr float fSeconds = 60.0f;
    auto drawSeries = [&](const plDynamicArray<plUInt32>& series, const plColorGammaUB& color)
    {
      if (series.GetCount() < 2)
        return;

      // the newest second at the right edge
      plHybridArray<plVec2, 64> points;
      const plUInt32 uiCount = series.GetCount();
      for (plUInt32 i = 0; i < uiCount; ++i)
      {
        const float fAge = static_cast<float>(uiCount - 1 - i);
        const float x = plot.x + plot.width * (1.0f - fAge / (fSeconds - 1.0f));
        const float y = plot.y + plot.height * (1.0f - static_cast<float>(series[i]) / static_cast<float>(uiMax));
        if (x >= plot.x)
          points.PushBack(plVec2(x, y));
      }
      m_Writer.Polyline(points, color, 1.75f);
    };

    drawSeries(instance.m_ReceivedBytesPerSecond, ReceivedColor());
    drawSeries(instance.m_SentBytesPerSecond, SentColor());

    m_Writer.Text(plRectFloat(plot.x, plot.y + plot.height + 6, 120, 12), "60 s ago", Dim(), MinFontSize);
    m_Writer.Text(plRectFloat(plot.x + plot.width - 120, plot.y + plot.height + 6, 120, 12), "now", Dim(), MinFontSize, plUiTextHAlign::Right);

    m_Writer.Rect(plRectFloat(plot.x + plot.width * 0.5f - 90, plot.y + plot.height + 10, 10, 3), SentColor());
    m_Writer.Text(plRectFloat(plot.x + plot.width * 0.5f - 76, plot.y + plot.height + 5, 60, 12), "sent", Muted(), MinFontSize);
    m_Writer.Rect(plRectFloat(plot.x + plot.width * 0.5f + 10, plot.y + plot.height + 10, 10, 3), ReceivedColor());
    m_Writer.Text(plRectFloat(plot.x + plot.width * 0.5f + 24, plot.y + plot.height + 5, 60, 12), "received", Muted(), MinFontSize);
  }

  // the top senders and receivers of the last five seconds
  {
    const float fTop = plot.y + plot.height + 28.0f;
    const float fColumn = (fWidth - 3 * s_fPad) * 0.5f;

    auto drawTop = [&](float x, plStringView sTitle, const plHybridArray<plPlayScenarioRunner::Instance::Traffic, 5>& top, const plColorGammaUB& color)
    {
      m_Writer.Rect(plRectFloat(x, fTop + 5, 3, 10), color);
      m_Writer.Text(plRectFloat(x + 8, fTop, fColumn - 8, 18), sTitle, Muted(), FontSize - 2);

      if (top.IsEmpty())
      {
        m_Writer.Text(plRectFloat(x + 8, fTop + 20, fColumn - 8, 16), "nothing in the last five seconds", Dim(), FontSize - 2);
        return;
      }

      for (plUInt32 i = 0; i < top.GetCount(); ++i)
      {
        const plPlayScenarioRunner::Instance::Traffic& traffic = top[i];
        const float y = fTop + 20.0f + i * 18.0f;

        plStringBuilder sRate, sWhat;
        FormatRate(traffic.m_fBytesPerSecond, sRate);
        sWhat.SetFormat("{}  {}{}{}", traffic.m_sCategory, traffic.m_sName, traffic.m_sObject.IsEmpty() ? "" : "  on ", traffic.m_sObject);

        m_Writer.Text(plRectFloat(x + 8, y, 70, 16), sRate, Foreground(), FontSize - 2, plUiTextHAlign::Right, plUiTextVAlign::Center, true);
        m_Writer.Text(plRectFloat(x + 86, y, fColumn - 94, 16), sWhat, Foreground(), FontSize - 2);
      }
    };

    drawTop(s_fPad, "Top senders (last 5 s)", instance.m_TopSent, SentColor());
    drawTop(s_fPad * 2 + fColumn, "Top receivers (last 5 s)", instance.m_TopReceived, ReceivedColor());
  }

  if (instance.m_State != plPlayScenarioRunner::State::Running && !instance.m_sCaptureFile.IsEmpty())
  {
    plStringBuilder sCapture;
    sCapture.SetFormat("The instance ended; its last minute is in {} (summary next to it).", instance.m_sCaptureFile);
    m_Writer.Text(plRectFloat(s_fPad, fHeight - 22, fWidth - 2 * s_fPad, 16), sCapture, Muted(), FontSize - 2);
  }

  m_Writer.Publish(GetSurface()->GetBlackboard(), s_sDrawingEntry);
}

void plNetworkProfilerPanel::OnUiUpdate()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  if (!m_bBuilt)
  {
    m_uiSeenVersion = pRunner->GetVersion();
    BuildDocument();
    return;
  }

  if (pRunner->GetVersion() != m_uiSeenVersion)
  {
    m_uiSeenVersion = pRunner->GetVersion();
    Refresh();
    return;
  }

  if (GetSurface()->GetLogicalSize() != m_vDrawnSize)
    Draw();
}

void plNetworkProfilerPanel::RunCommand(plStringView sCommand)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();

  plStringBuilder sReply;
  const plResult result = pRunner->SendCommand(m_uiSelected, sCommand, sReply);
  sReply.ReplaceAll("\n", "  \xC2\xB7  ");

  plStringBuilder sLast;
  sLast.SetFormat("{}: {}", sCommand, sReply.IsEmpty() ? plStringView(result.Succeeded() ? "done" : "failed") : sReply.GetView());
  m_sLastReply = sLast;

  if (result.Failed())
    plLog::Warning("Network Profiler: '{}' on '{}' failed: {}", sCommand, pRunner->GetInstances()[m_uiSelected].m_Launch.m_sInstanceName, sReply);

  Draw();
}

void plNetworkProfilerPanel::OnUiEvent(const plMsgUiEvent& event)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  const plStringView sId = event.m_sIdentifier.GetView();
  if (sId == "Profiler.select" && event.m_iItemIndex >= 0)
  {
    m_uiSelected = static_cast<plUInt32>(event.m_iItemIndex);
    m_sLastReply.Clear();
    Refresh();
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
}
