#include <EditorPluginNetworking/EditorPluginNetworkingPCH.h>

#include <EditorPluginNetworking/PlayScenario/NetworkProfilerPanel.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioActions.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioRunner.h>
#include <GuiFoundation/Action/ActionManager.h>
#include <GuiFoundation/Action/ActionMapManager.h>
#include <GuiFoundation/Action/StandardMenus.h>

// clang-format off
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plPlayScenarioAction, 1, plRTTINoAllocator)
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

plActionDescriptorHandle plPlayScenarioActions::s_hPlayScenario;

namespace
{
  constexpr const char* s_szIcon = ":/AssetIcons/PlayScenario.svg";
  constexpr const char* s_szStop = "stop";
  constexpr const char* s_szPanel = "panel";
  constexpr const char* s_szProfiler = "profiler";
  constexpr const char* s_szClients = "clients:";

  void OpenPanel(plStringView sPanelId = plPlayScenarioPanel::PanelId)
  {
    plApplicationPanelsHost* pHost = plApplicationPanelsMenuAction::s_pHost;
    if (pHost != nullptr && pHost->HasPanel(sPanelId) && !pHost->IsPanelOpen(sPanelId))
      pHost->SetPanelOpen(sPanelId, true);
  }
} // namespace

void plPlayScenarioActions::RegisterActions()
{
  s_hPlayScenario = PL_REGISTER_ACTION_AND_DYNAMIC_MENU_1("Scene.PlayScenario", plActionScope::Document, "Scene", "Ctrl+Shift+F5", plPlayScenarioAction, s_szIcon);
}

void plPlayScenarioActions::UnregisterActions()
{
  plActionManager::UnregisterAction(s_hPlayScenario);
}

void plPlayScenarioActions::MapActions()
{
  // another plugin's maps: they exist only if the scene plugin loaded first
  const char* szToolBars[] = {"EditorPluginScene_DocumentToolBar", "EditorPluginScene_Scene2ToolBar"};
  for (const char* szMapping : szToolBars)
  {
    if (plActionMap* pMap = plActionMapManager::GetActionMap(szMapping))
      pMap->MapAction(s_hPlayScenario, "SceneCategory", 0.6f);
    else
      plLog::Warning("Action map '{0}' not found - Play Scenario will not appear in that toolbar.", szMapping);
  }

  const char* szMenuBars[] = {"EditorPluginScene_DocumentMenuBar", "EditorPluginScene_Scene2MenuBar"};
  for (const char* szMapping : szMenuBars)
  {
    if (plActionMap* pMap = plActionMapManager::GetActionMap(szMapping))
      pMap->MapAction(s_hPlayScenario, "G.Scene/SceneCategory", 6.5f);
    else
      plLog::Warning("Action map '{0}' not found - Play Scenario will not appear in that menu.", szMapping);
  }
}

//////////////////////////////////////////////////////////////////////////

plPlayScenarioAction::plPlayScenarioAction(const plActionContext& context, const char* szName, const char* szIconPath)
  : plDynamicActionAndMenuAction(context, szName, szIconPath)
{
  if (plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton())
    pRunner->m_ChangedEvent.AddEventHandler(plMakeDelegate(&plPlayScenarioAction::RunnerChanged, this));

  UpdateState();
}

plPlayScenarioAction::~plPlayScenarioAction()
{
  if (plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton())
    pRunner->m_ChangedEvent.RemoveEventHandler(plMakeDelegate(&plPlayScenarioAction::RunnerChanged, this));
}

void plPlayScenarioAction::GetEntries(plDynamicArray<plDynamicMenuAction::Item>& out_entries)
{
  using CheckMark = plDynamicMenuAction::Item::CheckMark;

  out_entries.Clear();

  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  plHybridArray<plPlayScenarioRunner::Choice, 8> choices;
  plPlayScenarioRunner::GetChoices(choices);

  // the built-in templates, then the project's scenario assets under their own heading
  bool bAssetHeading = false;
  for (const plPlayScenarioRunner::Choice& choice : choices)
  {
    if (!bAssetHeading && !choice.m_sKey.StartsWith("builtin:"))
    {
      bAssetHeading = true;
      out_entries.ExpandAndGetRef().m_ItemFlags.Add(plDynamicMenuAction::Item::ItemFlags::Separator);
    }

    plDynamicMenuAction::Item& item = out_entries.ExpandAndGetRef();
    item.m_sDisplay = choice.m_sTitle;
    item.m_UserValue = choice.m_sKey;
    item.m_CheckState = choice.m_sKey == pRunner->GetCurrentScenario() ? CheckMark::Checked : CheckMark::Unchecked;
  }

  out_entries.ExpandAndGetRef().m_ItemFlags.Add(plDynamicMenuAction::Item::ItemFlags::Separator);

  // the clients of a built-in mode, chosen apart from it; Solo and scenario assets have none to choose
  const plUInt32 uiMaxClients = plPlayScenarioRunner::GetMaxClients(pRunner->GetCurrentScenario());
  if (uiMaxClients > 0)
  {
    const plUInt32 uiClients = pRunner->GetClientCount(pRunner->GetCurrentScenario());
    plStringBuilder sText;
    for (plUInt32 i = 1; i <= uiMaxClients; ++i)
    {
      plDynamicMenuAction::Item& item = out_entries.ExpandAndGetRef();
      sText.SetFormat("{} {}", i, i == 1 ? "client" : "clients");
      item.m_sDisplay = sText;
      sText.SetFormat("{}{}", s_szClients, i);
      item.m_UserValue = plString(sText);
      item.m_CheckState = i == uiClients ? CheckMark::Checked : CheckMark::Unchecked;
    }

    out_entries.ExpandAndGetRef().m_ItemFlags.Add(plDynamicMenuAction::Item::ItemFlags::Separator);
  }

  if (pRunner->IsRunning())
  {
    plDynamicMenuAction::Item& stop = out_entries.ExpandAndGetRef();
    stop.m_sDisplay = "Stop All Instances";
    stop.m_UserValue = plString(s_szStop);
  }

  plDynamicMenuAction::Item& panel = out_entries.ExpandAndGetRef();
  panel.m_sDisplay = "Show Instances";
  panel.m_UserValue = plString(s_szPanel);

  plDynamicMenuAction::Item& profiler = out_entries.ExpandAndGetRef();
  profiler.m_sDisplay = "Show Network Profiler";
  profiler.m_UserValue = plString(s_szProfiler);
}

void plPlayScenarioAction::Execute(const plVariant& value)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  // the button: stops a running session, otherwise starts the current scenario; the panels stay as the user left them
  if (!value.IsValid())
  {
    if (pRunner->IsRunning())
      pRunner->StopAll();
    else
      pRunner->Start(pRunner->GetCurrentScenario(), GetContext().m_pDocument).IgnoreResult();
    return;
  }

  // the menu chooses what the button starts next
  const plString sValue = value.ConvertTo<plString>();
  if (sValue == s_szStop)
  {
    pRunner->StopAll();
  }
  else if (sValue == s_szPanel)
  {
    OpenPanel();
  }
  else if (sValue == s_szProfiler)
  {
    OpenPanel(plNetworkProfilerPanel::PanelId);
  }
  else if (sValue.StartsWith(s_szClients))
  {
    plUInt32 uiClients = 0;
    if (plConversionUtils::StringToUInt(sValue.GetData() + plStringUtils::GetStringElementCount(s_szClients), uiClients).Succeeded())
      pRunner->SetClientCount(uiClients);
  }
  else
  {
    pRunner->SetCurrentScenario(sValue);
  }
}

void plPlayScenarioAction::RunnerChanged(const plPlayScenarioRunner& runner)
{
  PL_IGNORE_UNUSED(runner);
  UpdateState();
}

void plPlayScenarioAction::UpdateState()
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
  {
    SetEnabled(false);
    return;
  }

  if (pRunner->IsRunning())
    SetAdditionalDisplayString("Stop", false);
  else
    SetAdditionalDisplayString(pRunner->GetCurrentScenarioTitle(), false);

  SetEnabled(true);
}
