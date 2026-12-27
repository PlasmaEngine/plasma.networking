#include <EditorPluginNetworking/EditorPluginNetworkingPCH.h>

#if PL_ENABLED(PL_PLATFORM_WINDOWS)
#  include <Foundation/Basics/Platform/Win/IncludeWindows.h>
#  include <winsock2.h>
#  include <ws2tcpip.h>
#endif

#include <Core/System/Window.h>
#include <EditorFramework/Assets/AssetCurator.h>
#include <EditorFramework/EditorApp/EditorApp.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioAsset.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioRunner.h>
#include <EditorPluginScene/Scene/SceneDocument.h>
#include <EditorUi/Surface.h>
#include <EditorUi/Widgets.h>
#include <Foundation/IO/FileSystem/FileReader.h>
#include <Foundation/IO/JSONReader.h>
#include <Foundation/IO/OSFile.h>
#include <Foundation/System/Screen.h>
#include <Foundation/Threading/Lock.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <GameUiPlugin/Elements/UiElements.h>
#include <GuiFoundation/EngineUi/ApplicationPanels.h>
#include <GuiFoundation/UIServices/UIServices.h>
#include <ToolsFoundation/Application/ApplicationServices.h>
#include <ToolsFoundation/Project/ToolsProject.h>

PL_IMPLEMENT_SINGLETON(plPlayScenarioRunner);

namespace
{
  struct BuiltIn
  {
    const char* m_szKey;
    const char* m_szTitle;
    plPlayScenarioDesc::Mode m_Mode;
  };

  constexpr BuiltIn s_BuiltIns[] = {
    {"builtin:solo", "Solo", plPlayScenarioDesc::Mode::Solo},
    {"builtin:listen", "Listen server", plPlayScenarioDesc::Mode::ListenServer},
    {"builtin:dedicated", "Dedicated server", plPlayScenarioDesc::Mode::DedicatedServer},
  };

  const BuiltIn* FindBuiltIn(plStringView sKey)
  {
    for (const BuiltIn& builtIn : s_BuiltIns)
    {
      if (sKey == builtIn.m_szKey)
        return &builtIn;
    }
    return nullptr;
  }

  const plTime s_TickInterval = plTime::MakeFromMilliseconds(250);
  const plTime s_ServerTimeout = plTime::MakeFromSeconds(60);
} // namespace

plPlayScenarioRunner::plPlayScenarioRunner()
  : m_SingletonRegistrar(this)
{
}

plPlayScenarioRunner::~plPlayScenarioRunner()
{
  m_Timers.StopAll();

  // the group's destructor ends every process that still runs
  m_pGroup.Clear();
}

void plPlayScenarioRunner::GetChoices(plDynamicArray<Choice>& out_choices)
{
  out_choices.Clear();

  for (const BuiltIn& builtIn : s_BuiltIns)
  {
    Choice& choice = out_choices.ExpandAndGetRef();
    choice.m_sKey = builtIn.m_szKey;
    choice.m_sTitle = builtIn.m_szTitle;
  }

  plHybridArray<Choice, 8> assets;
  {
    auto assetTable = plAssetCurator::GetSingleton()->GetKnownAssets();
    for (auto it : *assetTable)
    {
      const plAssetInfo* pInfo = it.Value();
      if (pInfo->m_pDocumentTypeDescriptor == nullptr || pInfo->m_pDocumentTypeDescriptor->m_sDocumentTypeName != plPlayScenarioAssetDocumentManager::DocumentTypeName)
        continue;

      plStringBuilder sGuid;
      Choice& choice = assets.ExpandAndGetRef();
      choice.m_sKey = plConversionUtils::ToString(it.Key(), sGuid);
      choice.m_sTitle = plPathUtils::GetFileName(pInfo->m_Path.GetAbsolutePath());
    }
  }

  assets.Sort([](const Choice& a, const Choice& b)
    { return a.m_sTitle.Compare_NoCase(b.m_sTitle) < 0; });

  for (const Choice& choice : assets)
    out_choices.PushBack(choice);
}

void plPlayScenarioRunner::SetCurrentScenario(plStringView sKey)
{
  m_sCurrentScenario = sKey;
  ++m_uiVersion;
  Broadcast();
}

void plPlayScenarioRunner::Broadcast()
{
  if (m_uiBroadcastVersion == m_uiVersion)
    return;

  m_uiBroadcastVersion = m_uiVersion;
  m_ChangedEvent.Broadcast(*this);
}

void plPlayScenarioRunner::SetClientCount(plUInt32 uiClients)
{
  m_uiClients = plMath::Clamp(uiClients, 1u, plPlayScenarioDesc::MaxWindows);
  ++m_uiVersion;
  Broadcast();
}

plUInt32 plPlayScenarioRunner::GetClientCount(plStringView sKey) const
{
  const BuiltIn* pBuiltIn = FindBuiltIn(sKey);
  if (pBuiltIn == nullptr)
    return 0;

  return plMath::Min(m_uiClients, plPlayScenarioDesc::GetMaxClients(pBuiltIn->m_Mode));
}

plUInt32 plPlayScenarioRunner::GetMaxClients(plStringView sKey)
{
  const BuiltIn* pBuiltIn = FindBuiltIn(sKey);
  return pBuiltIn != nullptr ? plPlayScenarioDesc::GetMaxClients(pBuiltIn->m_Mode) : 0;
}

plString plPlayScenarioRunner::GetCurrentScenarioTitle() const
{
  // a built-in mode names its clients, which are chosen apart from it
  if (const BuiltIn* pBuiltIn = FindBuiltIn(m_sCurrentScenario))
  {
    if (pBuiltIn->m_Mode == plPlayScenarioDesc::Mode::Solo)
      return pBuiltIn->m_szTitle;

    const plUInt32 uiClients = GetClientCount(m_sCurrentScenario);
    plStringBuilder sTitle;
    sTitle.SetFormat("{} + {} {}", pBuiltIn->m_szTitle, uiClients, uiClients == 1 ? "client" : "clients");
    return sTitle;
  }

  plHybridArray<Choice, 8> choices;
  GetChoices(choices);
  for (const Choice& choice : choices)
  {
    if (choice.m_sKey == m_sCurrentScenario)
      return choice.m_sTitle;
  }
  return m_sCurrentScenario;
}

plResult plPlayScenarioRunner::ResolveScenario(plStringView sKey, plPlayScenarioDesc& out_desc) const
{
  if (const BuiltIn* pBuiltIn = FindBuiltIn(sKey))
  {
    plPlayScenarioDesc::MakeTemplate(pBuiltIn->m_Mode, m_uiClients, out_desc);
    return PL_SUCCESS;
  }

  // a scenario asset, by GUID or by path
  auto pAsset = plAssetCurator::GetSingleton()->FindSubAsset(sKey);
  if (!pAsset.isValid())
    return PL_FAILURE;

  const plUuid guid = pAsset->m_Data.m_Guid;
  pAsset = {};
  return plPlayScenarioAssetDocumentManager::LoadScenario(guid, out_desc);
}

bool plPlayScenarioRunner::IsRunning() const
{
  for (const Instance& instance : m_Instances)
  {
    if (instance.m_State == State::Waiting || instance.m_State == State::Starting || instance.m_State == State::Running)
      return true;
  }
  return false;
}

plResult plPlayScenarioRunner::Start(plStringView sScenarioKey, plDocument* pDocument)
{
  plSceneDocument* pScene = plDynamicCast<plSceneDocument*>(pDocument);
  if (pScene == nullptr || pScene->IsPrefab())
  {
    plEditorUiServices::MessageBoxWarning("A Play Scenario plays a scene: open the scene and start it from there.");
    return PL_FAILURE;
  }

  plPlayScenarioDesc desc;
  if (ResolveScenario(sScenarioKey, desc).Failed())
  {
    plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario '{}' cannot be read. The log says why.", sScenarioKey));
    return PL_FAILURE;
  }

  plStringBuilder sProblem;
  if (desc.Validate(sProblem).Failed())
  {
    plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario cannot run: {}", sProblem));
    return PL_FAILURE;
  }

  bool bServerInPlayer = false;
  if (CheckPrograms(desc, bServerInPlayer, sProblem).Failed())
  {
    plLog::Error("Play Scenario: {}", sProblem);
    plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario cannot start.\n\n{}", sProblem));
    return PL_FAILURE;
  }

  StopAll();
  SetCurrentScenario(sScenarioKey);

  // the scene once, for every instance
  plAssetCurator* pCurator = plAssetCurator::GetSingleton();
  pCurator->TransformAssetsForSceneExport(pCurator->GetActiveAssetProfile());
  if (pScene->ExportScene(false).Failed())
  {
    plEditorUiServices::MessageBoxWarning("The scene did not export, so the scenario cannot start. The log says why.");
    return PL_FAILURE;
  }

  plPlayScenarioLaunchContext context;
  context.m_sProjectDirectory = plToolsProject::GetSingleton()->GetProjectDirectory();

  {
    plStringBuilder sDataDir = pCurator->FindDataDirectoryForAsset(pScene->GetDocumentPath());
    plStringBuilder sScene = pScene->GetAssetDocumentManager()->GetAbsoluteOutputFileName(pScene->GetAssetDocumentTypeDescriptor(), pScene->GetDocumentPath(), "");
    if (sScene.MakeRelativeTo(sDataDir).Failed())
    {
      plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario cannot start: the exported scene '{}' is not in the data directory '{}'.", sScene, sDataDir));
      return PL_FAILURE;
    }
    sScene.MakeCleanPath();
    context.m_sScene = sScene;
  }

  {
    plStringBuilder sStatusDir = plApplicationServices::GetSingleton()->GetProjectPreferencesFolder();
    sStatusDir.AppendPath("PlayScenario");
    sStatusDir.MakeCleanPath();
    plOSFile::DeleteFolder(sStatusDir).IgnoreResult();
    if (plOSFile::CreateDirectoryStructure(sStatusDir).Failed())
    {
      plEditorUiServices::MessageBoxWarning(plFmt("The folder '{}' cannot be created.", sStatusDir));
      return PL_FAILURE;
    }
    context.m_sStatusDirectory = sStatusDir;
    m_sStatusDirectory = sStatusDir;

    // a fresh token per session for the instances' admin consoles, which only listen on this machine
    plStringBuilder sToken;
    for (plUInt32 i = 0; i < 2; ++i)
    {
      plStringBuilder sPart;
      plConversionUtils::ToString(plUuid::MakeUuid(), sPart);
      sToken.Append(sPart);
    }
    sToken.ReplaceAll("-", "");
    sToken.ReplaceAll("{", "");
    sToken.ReplaceAll("}", "");
    sToken.Append("\n");

    m_sAdminTokenFile = plStringBuilder(sStatusDir, "/admin.token");
    plOSFile tokenFile;
    if (tokenFile.Open(m_sAdminTokenFile, plFileOpenMode::Write).Succeeded() && tokenFile.Write(sToken.GetData(), sToken.GetElementCount()).Succeeded())
    {
      sToken.Trim("\n");
      m_sAdminToken = sToken;
    }
    else
    {
      m_sAdminToken.Clear();
      m_sAdminTokenFile.Clear();
      plLog::Warning("Play Scenario: the admin token cannot be written; the profiler's conditions and the lag spike are not available.");
    }
  }

  context.m_CommonArguments.PushBack("-profile");
  context.m_CommonArguments.PushBack(pCurator->GetActiveAssetProfile()->GetConfigName());

  plDynamicArray<plPlayScenarioLaunch> launches;
  if (plPlayScenario::BuildLaunches(desc, context, launches, sProblem).Failed())
  {
    plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario cannot run: {}", sProblem));
    return PL_FAILURE;
  }

  for (plPlayScenarioLaunch& launch : launches)
  {
    if (bServerInPlayer && launch.m_Role == plPlayScenarioRole::DedicatedServer)
    {
      plLog::Info("Play Scenario: this engine has no PlasmaServer, so the Player runs '{}' without a window.", launch.m_sInstanceName);
      plPlayScenario::RunServerInPlayer(launch);
    }

    // the editor's renderer, for the windows only: named to a headless process, it would open a GPU device there
    if (launch.m_bWindowed && plCommandLineUtils::GetGlobalInstance()->HasOption("-renderer"))
    {
      launch.m_Arguments.PushBack("-renderer");
      launch.m_Arguments.PushBack(plCommandLineUtils::GetGlobalInstance()->GetStringOption("-renderer"));
    }
  }

  m_Desc = desc;
  m_pGroup = PL_DEFAULT_NEW(plProcessGroup, "PlayScenario");
  m_Instances.Clear();
  m_bClientsReleased = false;

  bool bHasServer = false;
  for (const plPlayScenarioLaunch& launch : launches)
  {
    Instance& instance = m_Instances.ExpandAndGetRef();
    instance.m_Launch = launch;
    bHasServer |= launch.m_bIsServer;
  }

  plLog::Info("Play Scenario '{}': {} instance(s) on port {}.", GetCurrentScenarioTitle(), m_Instances.GetCount(), desc.m_uiPort);

  // the server first; the clients once it listens
  for (Instance& instance : m_Instances)
  {
    if (instance.m_Launch.m_bIsServer || !bHasServer)
      Launch(instance);

    if (instance.m_Launch.m_bIsServer && instance.m_State == State::Failed)
    {
      GiveUpWaitingClients();
      m_bClientsReleased = true;
      Broadcast();
      plEditorUiServices::MessageBoxWarning(plFmt("The Play Scenario cannot start: its server '{}' did not start, so no clients were started either. The log says more.", instance.m_Launch.m_sInstanceName));
      return PL_FAILURE;
    }
  }

  m_ServerLaunched = plTime::Now();
  m_bClientsReleased = !bHasServer;

  m_Timers.StopAll();
  m_uiTickTimer = m_Timers.Start(s_TickInterval, [this]()
    { Tick(); }, true);

  ++m_uiVersion;
  Broadcast();
  return PL_SUCCESS;
}

plResult plPlayScenarioRunner::WriteWindowConfig(const Instance& instance, plUInt32 uiWindowCount, plStringBuilder& out_sFile) const
{
  plDynamicArray<plScreenInfo> screens;
  if (plScreen::EnumerateScreens(screens).Failed() || screens.IsEmpty())
    return PL_FAILURE;

  const plUInt32 uiMonitor = m_Desc.m_uiMonitor < screens.GetCount() ? m_Desc.m_uiMonitor : 0;
  const plRectI32 area = plScreen::GetWorkArea(screens[uiMonitor]);

  // the smallest near-square grid that holds every window: one fills the area, two go side by side, three and four
  // into 2x2, five and six into 3x2, and so on
  const plInt32 iCount = static_cast<plInt32>(plMath::Max(uiWindowCount, 1u));
  plInt32 iColumns = 1;
  while (iColumns * iColumns < iCount)
    ++iColumns;
  const plInt32 iRows = (iCount + iColumns - 1) / iColumns;
  const plInt32 iSlot = plMath::Max(instance.m_Launch.m_iWindowSlot, 0);
  const plInt32 iColumn = iSlot % iColumns;
  const plInt32 iRow = (iSlot / iColumns) % iRows;

  const plInt32 iTileWidth = area.width / iColumns;
  const plInt32 iTileHeight = area.height / iRows;

  plWindowCreationDesc wnd;
  plStringBuilder sTitle;
  sTitle.SetFormat("{} - {}", instance.m_Launch.m_sInstanceName, plPlayScenarioRunner::GetRoleName(instance.m_Launch.m_Role));
  wnd.m_Title = sTitle;
  wnd.m_WindowMode = plWindowMode::WindowFixedResolution;
  wnd.m_iMonitor = static_cast<plInt8>(uiMonitor);
  wnd.m_Position = plVec2I32(area.x + iColumn * iTileWidth, area.y + iRow * iTileHeight);

  // the client area: the tile without the frame and title bar around it
  wnd.m_Resolution = plSizeU32(static_cast<plUInt32>(plMath::Max(iTileWidth - 16, 320)), static_cast<plUInt32>(plMath::Max(iTileHeight - 40, 240)));

  out_sFile.Set(m_sStatusDirectory, "/", instance.m_Launch.m_sInstanceName, ".Window.ddl");
  return wnd.SaveToDDL(out_sFile);
}

plString plPlayScenarioRunner::FindProgram(plStringView sName)
{
  // a program it does not find comes back as the bare file name, which plOSFile does not take
  const plString sPath = plEditorApp::GetSingleton()->FindToolApplication(plString(sName).GetData());
  return plPathUtils::IsAbsolutePath(sPath) && plOSFile::ExistsFile(sPath) ? sPath : plString();
}

plResult plPlayScenarioRunner::CheckPrograms(const plPlayScenarioDesc& desc, bool& out_bServerInPlayer, plStringBuilder& out_sProblem)
{
  bool bNeedsPlayer = false;
  bool bNeedsServer = false;
  for (const plPlayScenarioInstance& instance : desc.m_Instances)
  {
    if (instance.m_Role == plPlayScenarioRole::DedicatedServer)
      bNeedsServer = true;
    else
      bNeedsPlayer = true;
  }

  out_bServerInPlayer = bNeedsServer && FindProgram("PlasmaServer").IsEmpty();

  if ((bNeedsPlayer || out_bServerInPlayer) && FindProgram("Player").IsEmpty())
  {
    out_sProblem = "The Player program is missing from this engine, and every game window needs it. Install the engine again. "
                   "If you build the engine yourself, build the target 'Player'.";
    return PL_FAILURE;
  }

  return PL_SUCCESS;
}

void plPlayScenarioRunner::GiveUpWaitingClients()
{
  for (Instance& instance : m_Instances)
  {
    if (instance.m_State == State::Waiting)
      instance.m_State = State::Failed;
  }

  ++m_uiVersion;
}

void plPlayScenarioRunner::Launch(Instance& ref_instance)
{
  const plString sExecutable = FindProgram(ref_instance.m_Launch.m_sExecutable);
  if (sExecutable.IsEmpty())
  {
    plLog::Error("Play Scenario: '{}' did not start: the program {} is missing from this engine.", ref_instance.m_Launch.m_sInstanceName, ref_instance.m_Launch.m_sExecutable);
    ref_instance.m_State = State::Failed;
    ++m_uiVersion;
    return;
  }

  plProcessOptions opt;
  opt.m_sProcess = sExecutable;
  opt.m_sWorkingDirectory = plPathUtils::GetFileDirectory(sExecutable);
  opt.m_Arguments = ref_instance.m_Launch.m_Arguments;
  opt.m_bHideConsoleWindow = true;

  if (ref_instance.m_Launch.m_bWindowed && m_Desc.m_bTileWindows)
  {
    plUInt32 uiWindows = 0;
    for (const Instance& other : m_Instances)
      uiWindows += other.m_Launch.m_bWindowed ? 1 : 0;

    plStringBuilder sWindowFile;
    if (WriteWindowConfig(ref_instance, uiWindows, sWindowFile).Succeeded())
    {
      opt.m_Arguments.PushBack("-wnd");
      opt.m_Arguments.PushBack(sWindowFile);
    }
  }

  const plUInt32 uiIndex = static_cast<plUInt32>(&ref_instance - m_Instances.GetData());

  // the admin console the profiler panel talks to, and the traffic capture written when the session ends
  if (!m_sAdminTokenFile.IsEmpty() && m_Desc.m_uiPort + 100u + uiIndex <= 0xFFFFu)
  {
    ref_instance.m_uiAdminPort = static_cast<plUInt16>(m_Desc.m_uiPort + 100u + uiIndex);
    plStringBuilder sPort;
    sPort.SetFormat("{}", ref_instance.m_uiAdminPort);
    opt.m_Arguments.PushBack("-admin.port");
    opt.m_Arguments.PushBack(sPort);
    opt.m_Arguments.PushBack("-admin.tokenfile");
    opt.m_Arguments.PushBack(m_sAdminTokenFile);
  }

  ref_instance.m_sCaptureFile = plStringBuilder(m_sStatusDirectory, "/", ref_instance.m_Launch.m_sInstanceName, ".plNetCapture");
  opt.m_Arguments.PushBack("-net.profile");
  opt.m_Arguments.PushBack(ref_instance.m_sCaptureFile);

  // console output arrives on the group's reader threads; the tick hands it to the log
  opt.m_onStdOut = [this, uiIndex](plStringView sText)
  {
    PL_LOCK(m_LogMutex);
    plStringBuilder sLine;
    plHybridArray<plStringView, 8> lines;
    sText.Split(false, lines, "\n", "\r");
    for (plStringView sPart : lines)
    {
      sLine.SetFormat("{}\t{}", uiIndex, sPart);
      m_PendingLog.PushBack(sLine);
    }
  };
  opt.m_onStdError = opt.m_onStdOut;

  plStringBuilder sCmd;
  opt.BuildCommandLineString(sCmd);
  plLog::Info("Play Scenario: starting {}: {} {}", ref_instance.m_Launch.m_sInstanceName, sExecutable, sCmd);

  if (m_pGroup->Launch(opt).Failed())
  {
    plLog::Error("Play Scenario: '{}' did not start: the program {} could not be run.", ref_instance.m_Launch.m_sInstanceName, sExecutable);
    ref_instance.m_State = State::Failed;
    ++m_uiVersion;
    return;
  }

  ref_instance.m_iProcess = static_cast<plInt32>(m_pGroup->GetProcesses().GetCount()) - 1;
  ref_instance.m_State = State::Starting;
  ref_instance.m_Launched = plTime::Now();
  ++m_uiVersion;
}

void plPlayScenarioRunner::ReadStatus(Instance& ref_instance)
{
  if (ref_instance.m_Launch.m_sStatusFile.IsEmpty())
    return;

  plDynamicArray<plUInt8> content;
  {
    plOSFile file;
    if (file.Open(ref_instance.m_Launch.m_sStatusFile, plFileOpenMode::Read).Failed())
      return;
    file.ReadAll(content);
  }

  // the instance rewrites it every two seconds; the tick reads it more often
  const plUInt64 uiHash = plHashingUtils::xxHash64(content.GetData(), content.GetCount());
  if (uiHash == ref_instance.m_uiStatusHash)
    return;

  plRawMemoryStreamReader reader(content.GetData(), content.GetCount());
  plJSONReader json;
  if (json.Parse(reader).Failed() || json.GetTopLevelElementType() != plJSONReader::ElementType::Dictionary)
    return; // caught while it was being written: the next tick reads it again

  ref_instance.m_uiStatusHash = uiHash;

  const plVariantDictionary& root = json.GetTopLevelObject();

  auto getInt = [](const plVariantDictionary& dict, const char* szKey, plInt32 iDefault)
  {
    const plVariant* pValue = dict.GetValue(szKey);
    return pValue != nullptr && pValue->IsNumber() ? pValue->ConvertTo<plInt32>() : iDefault;
  };

  const plString sOldState = ref_instance.m_sGameState;
  const plInt32 iOldPlayers = ref_instance.m_iPlayers;
  const bool bOldConnected = ref_instance.m_bConnected;
  const bool bOldListening = ref_instance.m_bListening;
  const double fOldRtt = ref_instance.m_fRttMs;

  if (const plVariant* pState = root.GetValue("state"); pState != nullptr && pState->IsA<plString>())
    ref_instance.m_sGameState = pState->Get<plString>();

  ref_instance.m_iPlayers = getInt(root, "players", -1);
  ref_instance.m_iMaxPlayers = getInt(root, "maxPlayers", -1);

  if (const plVariant* pNet = root.GetValue("net"); pNet != nullptr && pNet->IsA<plVariantDictionary>())
  {
    const plVariantDictionary& net = pNet->Get<plVariantDictionary>();
    const plVariant* pConnected = net.GetValue("connected");
    const plVariant* pListening = net.GetValue("listening");
    const plVariant* pRtt = net.GetValue("rttMs");
    ref_instance.m_bConnected = pConnected != nullptr && pConnected->IsA<bool>() && pConnected->Get<bool>();
    ref_instance.m_bListening = pListening != nullptr && pListening->IsA<bool>() && pListening->Get<bool>();
    ref_instance.m_fRttMs = pRtt != nullptr && pRtt->IsNumber() ? pRtt->ConvertTo<double>() : 0.0;
  }

  if (const plVariant* pProfile = root.GetValue("netProfile"); pProfile != nullptr && pProfile->IsA<plVariantDictionary>())
  {
    const plVariantDictionary& profile = pProfile->Get<plVariantDictionary>();

    auto readSeries = [&](const char* szKey, plDynamicArray<plUInt32>& out_series)
    {
      out_series.Clear();
      const plVariant* pArray = profile.GetValue(szKey);
      if (pArray == nullptr || !pArray->IsA<plVariantArray>())
        return;
      for (const plVariant& value : pArray->Get<plVariantArray>())
        out_series.PushBack(value.IsNumber() ? value.ConvertTo<plUInt32>() : 0u);
    };

    auto readTop = [&](const char* szKey, plHybridArray<Instance::Traffic, 5>& out_top)
    {
      out_top.Clear();
      const plVariant* pArray = profile.GetValue(szKey);
      if (pArray == nullptr || !pArray->IsA<plVariantArray>())
        return;
      for (const plVariant& value : pArray->Get<plVariantArray>())
      {
        if (!value.IsA<plVariantDictionary>() || out_top.GetCount() == 5)
          continue;

        const plVariantDictionary& entry = value.Get<plVariantDictionary>();
        Instance::Traffic& traffic = out_top.ExpandAndGetRef();
        if (const plVariant* p = entry.GetValue("category"); p != nullptr && p->IsA<plString>())
          traffic.m_sCategory = p->Get<plString>();
        if (const plVariant* p = entry.GetValue("name"); p != nullptr && p->IsA<plString>())
          traffic.m_sName = p->Get<plString>();
        if (const plVariant* p = entry.GetValue("object"); p != nullptr && p->IsA<plString>())
          traffic.m_sObject = p->Get<plString>();
        if (const plVariant* p = entry.GetValue("bps"); p != nullptr && p->IsNumber())
          traffic.m_fBytesPerSecond = p->ConvertTo<double>();
      }
    };

    readSeries("sentBps", ref_instance.m_SentBytesPerSecond);
    readSeries("receivedBps", ref_instance.m_ReceivedBytesPerSecond);
    readTop("topSent", ref_instance.m_TopSent);
    readTop("topReceived", ref_instance.m_TopReceived);
    const plVariant* pOverhead = profile.GetValue("overheadShare");
    ref_instance.m_fOverheadShare = pOverhead != nullptr && pOverhead->IsNumber() ? pOverhead->ConvertTo<double>() : 0.0;
    ref_instance.m_uiBudgetSkips = static_cast<plUInt32>(plMath::Max(getInt(profile, "budgetSkips", 0), 0));
    ref_instance.m_uiPacketsLost = static_cast<plUInt32>(plMath::Max(getInt(profile, "packetsLost", 0), 0));

    // the profile changes every heartbeat
    ++m_uiVersion;
  }

  if (ref_instance.m_State == State::Starting)
    ref_instance.m_State = State::Running;

  if (sOldState != ref_instance.m_sGameState || iOldPlayers != ref_instance.m_iPlayers || bOldConnected != ref_instance.m_bConnected ||
      bOldListening != ref_instance.m_bListening || plMath::Abs(fOldRtt - ref_instance.m_fRttMs) >= 1.0)
  {
    ++m_uiVersion;
  }
}

void plPlayScenarioRunner::FlushLog()
{
  plDynamicArray<plString> lines;
  {
    PL_LOCK(m_LogMutex);
    lines.Swap(m_PendingLog);
  }

  for (const plString& sEntry : lines)
  {
    const char* szTab = sEntry.FindSubString("\t");
    if (szTab == nullptr)
      continue;

    plUInt32 uiIndex = 0;
    if (plConversionUtils::StringToUInt(plStringView(sEntry.GetData(), szTab), uiIndex).Failed() || uiIndex >= m_Instances.GetCount())
      continue;

    const plStringView sText(szTab + 1, sEntry.GetData() + sEntry.GetElementCount());
    const plStringView sName = m_Instances[uiIndex].m_Launch.m_sInstanceName;

    // the instance's own error and warning lines keep their weight in the editor's log
    if (sText.StartsWith("Error:") || sText.FindSubString("Error:") == sText.GetStartPointer() + 1)
      plLog::Error("[{}] {}", sName, sText);
    else if (sText.StartsWith("Warning:") || sText.FindSubString("Warning:") == sText.GetStartPointer() + 1)
      plLog::Warning("[{}] {}", sName, sText);
    else
      plLog::Info("[{}] {}", sName, sText);
  }
}

void plPlayScenarioRunner::Tick()
{
  FlushLog();

  if (m_pGroup == nullptr)
    return;

  const auto& processes = m_pGroup->GetProcesses();

  for (Instance& instance : m_Instances)
  {
    if (instance.m_iProcess < 0 || instance.m_iProcess >= static_cast<plInt32>(processes.GetCount()))
      continue;

    if (instance.m_State != State::Starting && instance.m_State != State::Running)
      continue;

    const plProcess& process = processes[instance.m_iProcess];
    if (process.GetState() == plProcessState::Finished)
    {
      instance.m_iExitCode = process.GetExitCode();
      instance.m_State = instance.m_iExitCode == 0 ? State::Exited : State::Crashed;

      if (instance.m_State == State::Crashed)
      {
        plLog::Error("Play Scenario: '{}' ended with exit code {} (0x{}). If it crashed, its dump is in the CrashDumps folder of its app data. The other instances keep running.",
          instance.m_Launch.m_sInstanceName, instance.m_iExitCode, plArgU(static_cast<plUInt32>(instance.m_iExitCode), 8, true, 16, true));
      }
      else
      {
        plLog::Info("Play Scenario: '{}' quit.", instance.m_Launch.m_sInstanceName);
      }

      ++m_uiVersion;
      continue;
    }

    ReadStatus(instance);
  }

  // the clients go once the server listens, or after a minute without it saying so
  bool bServerEndedEarly = false;
  if (!m_bClientsReleased)
  {
    bool bServerReady = false;
    bool bServerGone = false;
    bool bStoppedByUser = false;
    for (const Instance& instance : m_Instances)
    {
      if (!instance.m_Launch.m_bIsServer)
        continue;

      bServerReady |= instance.m_bListening;
      bServerGone |= instance.m_State != State::Starting && instance.m_State != State::Running;
      bStoppedByUser |= instance.m_State == State::Stopped;
    }

    const bool bTimedOut = plTime::Now() - m_ServerLaunched > s_ServerTimeout;
    if (bServerReady || bTimedOut || bServerGone)
    {
      if (bTimedOut && !bServerReady)
        plLog::Warning("Play Scenario: the server did not report that it listens within {} s; starting the clients anyway.", s_ServerTimeout.GetSeconds());

      if (bServerGone && !bServerReady)
      {
        plLog::Error("Play Scenario: the server ended before it listened; the clients are not started.");
        GiveUpWaitingClients();
        bServerEndedEarly = !bStoppedByUser;
      }
      else
      {
        for (Instance& instance : m_Instances)
        {
          if (instance.m_State == State::Waiting)
            Launch(instance);
        }
      }

      m_bClientsReleased = true;
      ++m_uiVersion;
    }
  }

  if (!IsRunning())
  {
    FlushLog();
    m_Timers.Stop(m_uiTickTimer);
    m_uiTickTimer = 0;
  }

  Broadcast();

  // last: the editor goes on ticking while the message is open
  if (bServerEndedEarly)
    plEditorUiServices::MessageBoxWarning("The server of the Play Scenario ended before anybody could join, so no clients were started. The log says why.");
}

void plPlayScenarioRunner::StopInstance(plUInt32 uiInstance)
{
  if (uiInstance >= m_Instances.GetCount() || m_pGroup == nullptr)
    return;

  Instance& instance = m_Instances[uiInstance];
  if (instance.m_State == State::Waiting)
  {
    instance.m_State = State::Stopped;
    ++m_uiVersion;
    return;
  }

  if (instance.m_iProcess < 0 || (instance.m_State != State::Starting && instance.m_State != State::Running))
    return;

  // the group owns the process; ending one early leaves the group as it is
  plProcess& process = const_cast<plProcess&>(m_pGroup->GetProcesses()[instance.m_iProcess]);
  process.Terminate().IgnoreResult();
  instance.m_State = State::Stopped;
  ++m_uiVersion;
  Broadcast();
}

void plPlayScenarioRunner::StopAll()
{
  m_Timers.StopAll();
  m_uiTickTimer = 0;

  if (m_pGroup != nullptr)
  {
    m_pGroup->TerminateAll().IgnoreResult();
    FlushLog();
    m_pGroup.Clear();
  }

  for (Instance& instance : m_Instances)
  {
    if (instance.m_State == State::Waiting || instance.m_State == State::Starting || instance.m_State == State::Running)
      instance.m_State = State::Stopped;
  }

  ++m_uiVersion;
  Broadcast();
}

plResult plPlayScenarioRunner::SendCommand(plUInt32 uiInstance, plStringView sCommand, plStringBuilder& out_sReply)
{
  out_sReply.Clear();

  if (uiInstance >= m_Instances.GetCount())
    return PL_FAILURE;

  const Instance& instance = m_Instances[uiInstance];
  if (instance.m_uiAdminPort == 0 || m_sAdminToken.IsEmpty() || instance.m_State != State::Running)
  {
    out_sReply = "The instance is not running, or has no admin console.";
    return PL_FAILURE;
  }

  return RunAdminCommand(instance.m_uiAdminPort, m_sAdminToken, sCommand, out_sReply);
}

plResult plPlayScenarioRunner::RunAdminCommand(plUInt16 uiPort, plStringView sToken, plStringView sCommand, plStringBuilder& out_sReply)
{
  out_sReply.Clear();

#if PL_ENABLED(PL_PLATFORM_WINDOWS)
  // once per process, from whichever thread asks first
  static const bool s_bWinsock = []()
  {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  if (!s_bWinsock)
    return PL_FAILURE;

  SOCKET hSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (hSocket == INVALID_SOCKET)
    return PL_FAILURE;
  PL_SCOPE_EXIT(closesocket(hSocket));

  // the admin console is on this machine: a second is plenty for every step
  DWORD uiTimeoutMs = 1000;
  setsockopt(hSocket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&uiTimeoutMs), sizeof(uiTimeoutMs));
  setsockopt(hSocket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&uiTimeoutMs), sizeof(uiTimeoutMs));

  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(uiPort);
  inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  if (connect(hSocket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
  {
    out_sReply.SetFormat("The admin console does not answer on port {}.", uiPort);
    return PL_FAILURE;
  }

  plStringBuilder sPending;
  auto readLine = [&](plStringBuilder& out_sLine) -> bool
  {
    while (true)
    {
      if (const char* szEnd = sPending.FindSubString("\n"))
      {
        out_sLine.SetSubString_FromTo(sPending.GetData(), szEnd);
        out_sLine.Trim("\r");
        sPending.Shrink(static_cast<plUInt32>(plUnicodeUtils::CountUtf8Characters(sPending.GetData(), szEnd + 1)), 0);
        return true;
      }

      char buffer[1024];
      const int iRead = recv(hSocket, buffer, sizeof(buffer) - 1, 0);
      if (iRead <= 0)
        return false;
      buffer[iRead] = 0;
      sPending.Append(buffer);
    }
  };

  auto sendLine = [&](plStringView sLine) -> bool
  {
    plStringBuilder sOut(sLine, "\n");
    return send(hSocket, sOut.GetData(), static_cast<int>(sOut.GetElementCount()), 0) == static_cast<int>(sOut.GetElementCount());
  };

  plStringBuilder sLine;
  if (!readLine(sLine) || !sLine.StartsWith("plasma-admin"))
  {
    out_sReply = sLine.IsEmpty() ? plStringView("The admin console did not greet.") : sLine.GetView();
    return PL_FAILURE;
  }

  if (!sendLine(plStringBuilder("auth ", sToken)) || !readLine(sLine) || !sLine.StartsWith("OK"))
  {
    out_sReply = "The admin console refused the session's token.";
    return PL_FAILURE;
  }

  if (!sendLine(sCommand))
    return PL_FAILURE;

  // the reply's lines, then OK or ERR
  bool bOk = false;
  while (readLine(sLine))
  {
    if (sLine == "OK" || sLine.StartsWith("OK "))
    {
      bOk = true;
      break;
    }
    if (sLine.StartsWith("ERR"))
      break;

    if (!out_sReply.IsEmpty())
      out_sReply.Append("\n");
    out_sReply.Append(sLine);
  }

  sendLine("exit");
  return bOk ? PL_SUCCESS : PL_FAILURE;
#else
  PL_IGNORE_UNUSED(uiPort);
  PL_IGNORE_UNUSED(sToken);
  PL_IGNORE_UNUSED(sCommand);
  out_sReply = "The admin console is only reached from Windows.";
  return PL_FAILURE;
#endif
}

plStringView plPlayScenarioRunner::GetStateName(State state)
{
  switch (state)
  {
    case State::Waiting:
      return "waiting for the server";
    case State::Starting:
      return "starting";
    case State::Running:
      return "running";
    case State::Exited:
      return "quit";
    case State::Crashed:
      return "crashed";
    case State::Stopped:
      return "stopped";
    case State::Failed:
      return "did not start";
  }
  return "";
}

plStringView plPlayScenarioRunner::GetRoleName(plPlayScenarioRole::Enum role)
{
  switch (role)
  {
    case plPlayScenarioRole::DedicatedServer:
      return "Dedicated server";
    case plPlayScenarioRole::ListenServer:
      return "Listen server";
    case plPlayScenarioRole::HeadlessClient:
      return "Headless client";
    default:
      return "Client";
  }
}

//////////////////////////////////////////////////////////////////////////
// Panel

namespace
{
  constexpr float s_fToolbarHeight = 30.0f;
  constexpr float s_fRowHeight = 36.0f;

  plColorGammaUB StateColor(plPlayScenarioRunner::State state, bool bReady)
  {
    using State = plPlayScenarioRunner::State;
    switch (state)
    {
      case State::Running:
        return bReady ? plColorGammaUB(80, 200, 120) : plColorGammaUB(230, 180, 60);
      case State::Waiting:
      case State::Starting:
        return plColorGammaUB(230, 180, 60);
      case State::Crashed:
      case State::Failed:
        return plColorGammaUB(230, 80, 70);
      default:
        return plColorGammaUB(120, 120, 128);
    }
  }
} // namespace

plPlayScenarioPanel::plPlayScenarioPanel()
  : plEditorUiContent("PlayScenario")
{
}

void plPlayScenarioPanel::Register()
{
  plEditorUiApplicationPanels::SetIcon(PanelId, plEditorUi::IconPath(plEditorUi::Icon::Play));
  plEditorUiApplicationPanels::SetTitle(PanelId, "Play Scenario");

  plEditorUiApplicationPanelDesc desc;
  desc.m_sId = PanelId;
  desc.m_sTabWith = "Panel.Log";
  desc.m_Role = plEditorUiDockRole::Bottom;
  desc.m_bOpenByDefault = false;
  desc.m_CreateContent = []() -> plUniquePtr<plEditorUiContent>
  { return PL_DEFAULT_NEW(plPlayScenarioPanel); };
  plEditorUiApplicationPanels::Register(desc);
}

void plPlayScenarioPanel::Unregister()
{
  plEditorUiApplicationPanels::Unregister(PanelId);
}

plUiDocumentResourceHandle plPlayScenarioPanel::BuildRowTemplate()
{
  using namespace plEditorUi;

  plUiPanel* row = Panel();
  row->m_Color = plColorGammaUB(0, 0, 0, 0);

  // the state dot: a solid image tinted per row
  plUiBoundImage* dot = PL_DEFAULT_NEW(plUiBoundImage);
  row->m_Children.PushBack(dot);
  dot->m_BrushMode = plUiBrushMode::Solid;
  dot->m_Color = plColorGammaUB(255, 255, 255, 255);
  dot->m_sTintBinding = "Dot";
  dot->m_vAnchorMin = dot->m_vAnchorMax = plVec2(0, 0.5f);
  dot->m_vOffsets = plVec4(12, -5, 10, 10);
  dot->m_vCornerRadius = plVec4(5);

  plUiText* name = Text(row, "", "Name");
  name->m_vAnchorMax.y = 0;
  name->m_vOffsets = plVec4(32, 3, 90, 17);
  name->m_uiFontSize = FontSize - 1;

  plUiText* line = Text(row, "", "Line");
  line->m_vAnchorMax.y = 0;
  line->m_vOffsets = plVec4(32, 19, 90, 14);
  line->m_uiFontSize = FontSize - 3;
  line->m_Color = Dim();

  plUiButton* stop = TextButton(row, "Stop", "Scenario.stop");
  stop->m_vAnchorMin = stop->m_vAnchorMax = plVec2(1, 0.5f);
  stop->m_vOffsets = plVec4(-70, -11, 60, 22);
  stop->m_sVisibleBinding = "CanStop";

  plUiPanel* rule = Panel(row);
  rule->m_vAnchorMin.y = 1;
  rule->m_vOffsets = plVec4(0, -1, 0, 1);
  rule->m_Color = Line();

  return Finish(row);
}

void plPlayScenarioPanel::BuildDocument()
{
  using namespace plEditorUi;

  m_bBuilt = true;

  plUiPanel* root = Panel();
  root->m_Color = Background();

  plUiPanel* toolbar = Panel(root);
  toolbar->m_vAnchorMax.y = 0;
  toolbar->m_vOffsets = plVec4(0, 0, 0, s_fToolbarHeight);
  toolbar->m_Color = Surface();

  plUiText* summary = Text(toolbar, "", "Scenario.Summary");
  summary->m_vOffsets = plVec4(10, 0, 110, 0);
  summary->m_uiFontSize = FontSize - 1;
  summary->m_Color = Muted();

  plUiButton* stopAll = TextButton(toolbar, "Stop all", "Scenario.stopAll");
  stopAll->m_vAnchorMin = stopAll->m_vAnchorMax = plVec2(1, 0.5f);
  stopAll->m_vOffsets = plVec4(-90, -11, 80, 22);
  stopAll->m_sDisabledBinding = "Scenario.Idle";

  plUiPanel* listArea = Panel(root);
  Fill(listArea, plVec4(0, s_fToolbarHeight + 1, 0, 0));
  listArea->m_Color = plColorGammaUB(0, 0, 0, 0);

  plUiItemList* list = List(listArea, "Scenario.Rows", BuildRowTemplate(), s_fRowHeight);
  list->m_Color = plColorGammaUB(0, 0, 0, 0);

  plUiPanel* empty = EmptyState(listArea, Icon::Play, "No scenario has run yet",
    "Pick a Play Scenario in the menu next to Play: a server and its clients start in their own processes.");
  empty->m_sVisibleBinding = "Scenario.Empty";

  SetDocument(Finish(root));
  Refresh();
}

void plPlayScenarioPanel::Refresh()
{
  plBlackboard& board = GetSurface()->GetBlackboard();

  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  const auto& instances = pRunner->GetInstances();
  const bool bRunning = pRunner->IsRunning();

  plStringBuilder sSummary;
  if (instances.IsEmpty())
    sSummary.SetFormat("Scenario: {}", pRunner->GetCurrentScenarioTitle());
  else
    sSummary.SetFormat("{} \xC2\xB7 {}", pRunner->GetCurrentScenarioTitle(), bRunning ? "running" : "ended");

  board.SetEntryValue("Scenario.Summary", plString(sSummary));
  board.SetEntryValue("Scenario.Idle", !bRunning);
  board.SetEntryValue("Scenario.Empty", instances.IsEmpty());

  plVariantArray rows;
  for (const plPlayScenarioRunner::Instance& instance : instances)
  {
    const bool bServer = instance.m_Launch.m_bIsServer;
    const bool bReady = bServer ? instance.m_bListening : instance.m_bConnected;

    plStringBuilder sLine = plPlayScenarioRunner::GetRoleName(instance.m_Launch.m_Role);
    sLine.Append(" \xC2\xB7 ", plPlayScenarioRunner::GetStateName(instance.m_State));

    if (instance.m_State == plPlayScenarioRunner::State::Running)
    {
      if (!instance.m_sGameState.IsEmpty() && instance.m_sGameState != "running")
        sLine.Append(" (", instance.m_sGameState, ")");

      if (bServer && instance.m_iPlayers >= 0)
        sLine.AppendFormat(" \xC2\xB7 {} of {} connected", instance.m_iPlayers, instance.m_iMaxPlayers);
      else if (!bServer)
        sLine.Append(instance.m_bConnected ? " \xC2\xB7 connected" : " \xC2\xB7 joining");

      if (!bServer && instance.m_bConnected)
        sLine.AppendFormat(" \xC2\xB7 {} ms", plArgF(instance.m_fRttMs, 0));
    }
    else if (instance.m_State == plPlayScenarioRunner::State::Crashed)
    {
      sLine.AppendFormat(" \xC2\xB7 exit code {}", instance.m_iExitCode);
    }

    plVariantDictionary data;
    data.Insert("Name", instance.m_Launch.m_sInstanceName);
    data.Insert("Line", plString(sLine));
    data.Insert("Dot", plColor(StateColor(instance.m_State, bReady)));
    data.Insert("CanStop", instance.m_State == plPlayScenarioRunner::State::Running || instance.m_State == plPlayScenarioRunner::State::Starting ||
                             instance.m_State == plPlayScenarioRunner::State::Waiting);
    rows.PushBack(data);
  }

  board.SetEntryValue("Scenario.Rows", rows);
}

void plPlayScenarioPanel::OnUiUpdate()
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

  if (pRunner->GetVersion() == m_uiSeenVersion)
    return;

  m_uiSeenVersion = pRunner->GetVersion();
  Refresh();
}

void plPlayScenarioPanel::OnUiEvent(const plMsgUiEvent& event)
{
  plPlayScenarioRunner* pRunner = plPlayScenarioRunner::GetSingleton();
  if (pRunner == nullptr)
    return;

  const plStringView sId = event.m_sIdentifier.GetView();
  if (sId == "Scenario.stopAll")
  {
    pRunner->StopAll();
  }
  else if (sId == "Scenario.stop" && event.m_iItemIndex >= 0)
  {
    pRunner->StopInstance(static_cast<plUInt32>(event.m_iItemIndex));
  }
}
