#include "NetworkPluginPCH.h"

#include <Core/GameApplication/GameApplicationBase.h>
#include <Core/World/RuntimeRole.h>
#include <Core/World/World.h>
#include <Foundation/Communication/GlobalEvent.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/Configuration/Startup.h>
#include <Foundation/Utilities/CommandLineOptions.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <GameEngine/GameApplication/ServerAdmin.h>
#include <GameEngine/GameState/GameState.h>
#include <NetworkPlugin/Core/Driver/DriverInterface.h>
#include <NetworkPlugin/Core/NetworkCommandLine.h>
#include <NetworkPlugin/WorldModule/NetworkWorldModule.h>

namespace
{
  plCommandLineOptionDoc opt_Host("network", "-net.host", "[port]", "Hosts a session on the main world once its scene is up: a server on a dedicated server, a listen server elsewhere.", "7777");
  plCommandLineOptionDoc opt_Connect("network", "-net.connect", "<address[:port]>", "Joins a session as a client. The process then loads no ServerOnly content.", "");
  plCommandLineOptionInt opt_MaxPlayers("network", "-net.maxplayers", "The connection limit of a session hosted with -net.host.", 0, 0, 4096);
  plCommandLineOptionBool opt_Public("network", "-net.public", "A host started with -net.host listens on every network. Without it a development build only accepts connections from this machine.", false);

  bool s_bAutoStart = true;
  plWorld* s_pStartedWorld = nullptr;
  plUInt32 s_uiStatusProvider = 0;

  plStringView GetOptionValue(plStringView sOption)
  {
    const plCommandLineUtils* pCmd = plCommandLineUtils::GetGlobalInstance();
    const plInt32 iIndex = pCmd->GetOptionIndex(sOption);
    if (iIndex < 0 || static_cast<plUInt32>(iIndex + 1) >= pCmd->GetParameterCount())
      return {};

    plStringView sValue = pCmd->GetParameter(iIndex + 1);
    if (sValue.StartsWith("-"))
      return {};

    return sValue;
  }

  plWorld* GetMainWorld()
  {
    plGameApplicationBase* pApp = plGameApplicationBase::GetGameApplicationBaseInstance();
    plGameState* pState = pApp != nullptr ? plDynamicCast<plGameState*>(pApp->GetActiveGameState()) : nullptr;
    return pState != nullptr ? pState->GetMainWorld() : nullptr;
  }

  /// Only while the world's read marker is held.
  const plNetworkWorldModule* GetModuleForReading(const plWorld* pWorld)
  {
    return pWorld != nullptr ? pWorld->GetModule<plNetworkWorldModule>() : nullptr;
  }

  plStringView RoleName(plNetworkRoleEnum::Enum role)
  {
    switch (role)
    {
      case plNetworkRoleEnum::Server:
        return "server";
      case plNetworkRoleEnum::Client:
        return "client";
      case plNetworkRoleEnum::Host:
        return "host";
      default:
        return "offline";
    }
  }

  void AdminNetStatus(plStringView sArgs, plServerAdminReply& out_reply)
  {
    PL_IGNORE_UNUSED(sArgs);

    const plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.AddLine("offline: no world is loaded");
      return;
    }

    PL_LOCK(pWorld->GetReadMarker());
    const plNetworkWorldModule* pModule = GetModuleForReading(pWorld);
    if (pModule == nullptr)
    {
      out_reply.AddLine("offline: the main world has no network session");
      return;
    }

    const plNetworkConfig& config = pModule->GetNetworkConfig();

    plHybridArray<plNetworkClient*, 32> clients;
    pModule->GetConnectedClients(clients);

    plStringBuilder sLine;
    sLine.SetFormat("{} on {}:{} ({}), {} of {} connected", RoleName(pModule->GetRole()), config.m_sServerAddress, config.m_uiServerPort,
      config.GetDriverName(), clients.GetCount(), config.m_uiConnectionLimit);
    out_reply.AddLine(sLine);
  }

  void AdminNetPlayers(plStringView sArgs, plServerAdminReply& out_reply)
  {
    PL_IGNORE_UNUSED(sArgs);

    const plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.AddLine("no session");
      return;
    }

    PL_LOCK(pWorld->GetReadMarker());
    const plNetworkWorldModule* pModule = GetModuleForReading(pWorld);
    if (pModule == nullptr)
    {
      out_reply.AddLine("no session");
      return;
    }

    plHybridArray<plNetworkClient*, 32> clients;
    pModule->GetConnectedClients(clients);

    // the transport's own numbers: the client records only learn a round trip from time sync, which runs on clients
    const plNetworkDriverInterface* pDriver = pModule->GetPeer() != nullptr ? pModule->GetPeer()->GetDriver() : nullptr;

    out_reply.AddLine("  id  rtt ms  loss %       sent   received");
    for (const plNetworkClient* pClient : clients)
    {
      const plNetworkStats stats = pDriver != nullptr ? pDriver->GetStats(pClient->m_Connection) : plNetworkStats();
      const double fLoss = stats.m_uiTotalPacketsSent > 0 ? 100.0 * stats.m_uiTotalPacketsLost / static_cast<double>(stats.m_uiTotalPacketsSent) : 0.0;

      plStringBuilder sLine;
      sLine.SetFormat("{}  {}  {}  {}  {}", plArgU(pClient->m_uiClientID, 4), plArgF(stats.m_fRountTripTime, 1, false, 6), plArgF(fLoss, 1, false, 6),
        plArgFileSize(stats.m_uiTotalBytesSent), plArgFileSize(stats.m_uiTotalBytesReceived));
      out_reply.AddLine(sLine);
    }

    if (clients.IsEmpty())
      out_reply.AddLine("(nobody connected)");
  }

  void AdminNetKick(plStringView sArgs, plServerAdminReply& out_reply)
  {
    plUInt32 uiClientID = 0;
    if (sArgs.IsEmpty() || plConversionUtils::StringToUInt(sArgs, uiClientID).Failed())
    {
      out_reply.Fail("net.kick <client id>; net.players lists the ids.");
      return;
    }

    plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.Fail("This process hosts no session.");
      return;
    }

    PL_LOCK(pWorld->GetWriteMarker());
    plNetworkWorldModule* pModule = pWorld->GetModule<plNetworkWorldModule>();
    if (pModule == nullptr || !(pModule->IsServer() || pModule->IsHost()))
    {
      out_reply.Fail("This process hosts no session.");
      return;
    }

    if (pModule->GetClient(uiClientID) == nullptr)
    {
      out_reply.Fail("No client has that id.");
      return;
    }

    pModule->KickClient(uiClientID, plNetworkDisconnectReason::Kicked);

    plStringBuilder sLine;
    sLine.SetFormat("kicked client {}", uiClientID);
    out_reply.AddLine(sLine);
  }

  void AdminNetSim(plStringView sArgs, plServerAdminReply& out_reply)
  {
    plCVar* pPreset = plCVar::FindCVarByName("net_sim_preset");
    if (pPreset == nullptr || pPreset->GetType() != plCVarType::String)
    {
      out_reply.Fail("The network simulator is not available.");
      return;
    }

    plCVarString* pPresetString = static_cast<plCVarString*>(pPreset);
    if (!sArgs.IsEmpty())
    {
      plStringBuilder sPreset = sArgs;
      sPreset.ToLower();
      if (sPreset == "off")
        sPreset = "none";

      *pPresetString = sPreset;
    }

    plStringBuilder sLine;
    sLine.SetFormat("conditions: {}", pPresetString->GetValue().IsEmpty() ? plStringView("none") : pPresetString->GetValue().GetView());
    out_reply.AddLine(sLine);
  }

  void ProvideStatus(plServerStatus& inout_status)
  {
    const plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
      return;

    PL_LOCK(pWorld->GetReadMarker());
    const plNetworkWorldModule* pModule = GetModuleForReading(pWorld);
    if (pModule == nullptr)
      return;

    const plNetworkConfig& config = pModule->GetNetworkConfig();

    plHybridArray<plNetworkClient*, 32> clients;
    pModule->GetConnectedClients(clients);

    if (pModule->IsServer() || pModule->IsHost())
    {
      inout_status.m_iPlayers = static_cast<plInt32>(clients.GetCount());
      inout_status.m_iMaxPlayers = config.m_uiConnectionLimit;
    }

    plStringBuilder sNet;
    sNet.SetFormat("{\"role\":\"{}\",\"connected\":{},\"listening\":{},\"port\":{},\"driver\":\"{}\",\"rttMs\":{}}", RoleName(pModule->GetRole()),
      pModule->IsConnected() ? "true" : "false", (pModule->IsServer() || pModule->IsHost()) && pModule->GetPeer() != nullptr ? "true" : "false",
      config.m_uiServerPort, config.GetDriverName(), plArgF(pModule->IsClient() ? pModule->GetRTT().GetMilliseconds() : 0.0, 1));
    inout_status.AddField("net", sNet);
  }

  void RegisterAdmin()
  {
    plServerAdmin::RegisterCommand("net.status", "role, address, driver and connection count", plServerAdmin::CommandHandler(&AdminNetStatus));
    plServerAdmin::RegisterCommand("net.players", "connected clients with round trip and loss", plServerAdmin::CommandHandler(&AdminNetPlayers));
    plServerAdmin::RegisterCommand("net.kick", "<id>: disconnects a client", plServerAdmin::CommandHandler(&AdminNetKick));
    plServerAdmin::RegisterCommand("net.sim", "[preset|off]: shows or sets the simulated network conditions", plServerAdmin::CommandHandler(&AdminNetSim));
    s_uiStatusProvider = plServerAdmin::AddStatusProvider(plServerAdmin::StatusProvider(&ProvideStatus));
  }

  void UnregisterAdmin()
  {
    plServerAdmin::UnregisterCommand("net.status");
    plServerAdmin::UnregisterCommand("net.players");
    plServerAdmin::UnregisterCommand("net.kick");
    plServerAdmin::UnregisterCommand("net.sim");
    plServerAdmin::RemoveStatusProvider(s_uiStatusProvider);
    s_uiStatusProvider = 0;
  }
} // namespace

// clang-format off
PL_BEGIN_SUBSYSTEM_DECLARATION(Network, NetworkCommandLine)

  BEGIN_SUBSYSTEM_DEPENDENCIES
    "Foundation",
    "Core"
  END_SUBSYSTEM_DEPENDENCIES

  ON_HIGHLEVELSYSTEMS_STARTUP
  {
    // a joining client leaves server content out of every scene it loads, the first one included
    if (plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Connect)
      plRuntimeRole::SetProcessRoles(plRuntimeRole::Client);

    s_pStartedWorld = nullptr;
    RegisterAdmin();
  }

  ON_HIGHLEVELSYSTEMS_SHUTDOWN
  {
    UnregisterAdmin();
    s_pStartedWorld = nullptr;

    if (plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Connect)
      plRuntimeRole::ResetProcessRoles();
  }

PL_END_SUBSYSTEM_DECLARATION;
// clang-format on

plNetworkCommandLine::Mode plNetworkCommandLine::GetMode()
{
  const plCommandLineUtils* pCmd = plCommandLineUtils::GetGlobalInstance();
  if (pCmd->GetOptionIndex("-net.connect") >= 0)
    return Mode::Connect;

  if (pCmd->GetOptionIndex("-net.host") >= 0)
    return Mode::Host;

  return Mode::None;
}

void plNetworkCommandLine::ApplyOptions(plNetworkConfig& inout_config)
{
  const Mode mode = GetMode();

  if (mode == Mode::Connect)
  {
    plStringView sTarget = GetOptionValue("-net.connect");
    if (sTarget.IsEmpty())
    {
      plLog::Warning("-net.connect needs an address; joining {}:{}.", inout_config.m_sServerAddress, inout_config.m_uiServerPort);
      return;
    }

    // "host:port"; an address with more than one ':' is IPv6 and takes no port here
    const char* szColon = sTarget.FindLastSubString(":");
    if (szColon != nullptr && sTarget.FindSubString(":") == szColon)
    {
      plUInt32 uiPort = 0;
      if (plConversionUtils::StringToUInt(plStringView(szColon + 1, sTarget.GetEndPointer()), uiPort).Succeeded() && uiPort > 0 && uiPort <= 65535)
        inout_config.m_uiServerPort = static_cast<plUInt16>(uiPort);
      else
        plLog::Warning("-net.connect: '{}' has no valid port; using {}.", sTarget, inout_config.m_uiServerPort);

      sTarget = plStringView(sTarget.GetStartPointer(), szColon);
    }

    inout_config.m_sServerAddress = sTarget;
    return;
  }

  if (mode == Mode::Host)
  {
    const plStringView sPort = GetOptionValue("-net.host");
    if (!sPort.IsEmpty())
    {
      plUInt32 uiPort = 0;
      if (plConversionUtils::StringToUInt(sPort, uiPort).Succeeded() && uiPort > 0 && uiPort <= 65535)
        inout_config.m_uiServerPort = static_cast<plUInt16>(uiPort);
      else
        plLog::Warning("-net.host: '{}' is not a port; using {}.", sPort, inout_config.m_uiServerPort);
    }

#if PL_ENABLED(PL_COMPILE_FOR_DEVELOPMENT)
    const bool bPublic = opt_Public.GetOptionValue(plCommandLineOption::LogMode::AlwaysIfSpecified);
#else
    const bool bPublic = true;
#endif
    inout_config.m_sServerAddress = bPublic ? "any" : "127.0.0.1";

    const plInt32 iMaxPlayers = opt_MaxPlayers.GetOptionValue(plCommandLineOption::LogMode::AlwaysIfSpecified);
    if (iMaxPlayers > 0)
      inout_config.m_uiConnectionLimit = static_cast<plUInt16>(plMath::Min(iMaxPlayers, 0xFFFF));
  }
}

bool plNetworkCommandLine::StartSession(plWorld* pWorld)
{
  const Mode mode = GetMode();
  if (mode == Mode::None || pWorld == nullptr)
    return false;

  PL_LOCK(pWorld->GetWriteMarker());

  plNetworkWorldModule* pModule = pWorld->GetOrCreateModule<plNetworkWorldModule>();
  if (pModule == nullptr)
    return false;

  if (pModule->GetRole() != plNetworkRoleEnum::Undefined || pModule->GetPeer() != nullptr)
  {
    // the game started a session of its own
    return false;
  }

  plNetworkConfig config = pModule->GetNetworkConfig();
  ApplyOptions(config);

  plNetworkSession* pSession = pModule->GetSession();

  if (mode == Mode::Connect)
  {
    plLog::Info("Networking: joining {}:{} ({}).", config.m_sServerAddress, config.m_uiServerPort, config.GetDriverName());
    return pSession->JoinSession(config);
  }

  pSession->SetMaxPlayers(config.m_uiConnectionLimit);

  const bool bDedicated = !plRuntimeRole::GetProcessRoles().IsSet(plRuntimeRole::Client);
  bool bStarted = false;
  if (bDedicated)
  {
    // a dedicated server has no local player, so it runs a plain server rather than the session's host
    pModule->SetNetworkConfig(config);
    bStarted = pModule->StartServer();
    if (bStarted)
      pSession->SetSessionState(plNetworkSessionState::Lobby);
  }
  else
  {
    bStarted = pSession->CreateSession(config);
  }

  if (bStarted)
  {
    // the line tools wait for before they start clients
    plLog::Info("Networking: listening on {}:{} as {} ({}, up to {} connections).", config.m_sServerAddress, config.m_uiServerPort,
      bDedicated ? "server" : "listen server", pModule->GetNetworkConfig().GetDriverName(), config.m_uiConnectionLimit);
  }
  else
  {
    plLog::Error("Networking: could not host on {}:{}. Is the port in use?", config.m_sServerAddress, config.m_uiServerPort);
  }

  return bStarted;
}

void plNetworkCommandLine::SetAutoStartEnabled(bool bEnabled)
{
  s_bAutoStart = bEnabled;
}

bool plNetworkCommandLine::IsAutoStartEnabled()
{
  return s_bAutoStart;
}

PL_ON_GLOBAL_EVENT(GameApp_BeginAppTick)
{
  PL_IGNORE_UNUSED(param0);
  PL_IGNORE_UNUSED(param1);
  PL_IGNORE_UNUSED(param2);
  PL_IGNORE_UNUSED(param3);

  if (!s_bAutoStart || plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::None)
    return;

  plGameApplicationBase* pApp = plGameApplicationBase::GetGameApplicationBaseInstance();
  plGameState* pState = pApp != nullptr ? plDynamicCast<plGameState*>(pApp->GetActiveGameState()) : nullptr;
  if (pState == nullptr || pState->GetMainWorld() == nullptr || pState->IsInLoadingScreen() || pState->IsLoadingSceneInBackground())
    return;

  // once per main world: a scene change brings a new world, a session the game stopped is not restarted
  plWorld* pWorld = pState->GetMainWorld();
  if (pWorld == s_pStartedWorld)
    return;

  s_pStartedWorld = pWorld;
  plNetworkCommandLine::StartSession(pWorld);
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Core_Implementation_NetworkCommandLine);
