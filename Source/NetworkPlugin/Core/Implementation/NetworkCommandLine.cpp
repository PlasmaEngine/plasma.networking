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
#include <NetworkPlugin/Core/NetworkPeer.h>
#include <NetworkPlugin/Core/NetworkProfiler.h>
#include <NetworkPlugin/Core/NetworkSimulation.h>
#include <NetworkPlugin/WorldModule/NetworkWorldModule.h>

namespace
{
  plCommandLineOptionDoc opt_Host("network", "-net.host", "[port]", "Hosts a session on the main world once its scene is up: a server on a dedicated server, a listen server elsewhere.", "7777");
  plCommandLineOptionBool opt_Dedicated("network", "-net.dedicated", "With -headless: makes this process a dedicated server without a local player, as PlasmaServer is.", false);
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

  /// -net.dedicated: gives a headless Player the application tag that PlasmaServer has. The engine and the scripts then
  /// take it for a dedicated server.
  void ApplyDedicatedOption()
  {
    if (!opt_Dedicated.GetOptionValue(plCommandLineOption::LogMode::AlwaysIfSpecified) || plGameApplicationBase::IsDedicatedServer())
      return;

    if (plGameApplicationBase::GetGameApplicationBaseInstance() == nullptr || !plGameApplicationBase::IsHeadless() ||
        plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Connect)
    {
      plLog::Warning("-net.dedicated is ignored: it needs -headless and does not go together with -net.connect.");
      return;
    }

    // plStartup keeps the pointer longer than this plugin is loaded, and the text of a hashed string is never freed
    plHashedString sTag;
    sTag.Assign("server");
    plStartup::AddApplicationTag(sTag.GetData());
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

      // the sizes are right-aligned under their headings
      plStringBuilder sSent, sReceived, sLine;
      sSent.SetFormat("{}", plArgFileSize(stats.m_uiTotalBytesSent));
      sReceived.SetFormat("{}", plArgFileSize(stats.m_uiTotalBytesReceived));
      sLine.SetFormat("{}  {}  {}  {}{}  {}{}", plArgU(pClient->m_uiClientID, 4), plArgF(stats.m_fRountTripTime, 1, false, 6), plArgF(fLoss, 1, false, 6),
        plStringView("         ", 9 - plMath::Min(9u, sSent.GetCharacterCount())), sSent,
        plStringView("         ", 9 - plMath::Min(9u, sReceived.GetCharacterCount())), sReceived);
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

  // a lag spike started with net.spike: the conditions it replaced come back at s_SpikeEnd
  const plNetworkPeer* s_pSpikePeer = nullptr;
  plNetworkSimulationSettings s_SpikeSaved;
  bool s_bSpikeSavedFollow = true;
  plTime s_SpikeEnd;

  void EndSpike(plNetworkWorldModule* pModule)
  {
    if (s_pSpikePeer == nullptr)
      return;

    if (pModule != nullptr && pModule->GetPeer() == s_pSpikePeer && pModule->GetPeer()->GetSimulator() != nullptr)
    {
      plNetworkSimulator* pSimulator = pModule->GetPeer()->GetSimulator();
      pSimulator->SetSettings(s_SpikeSaved);
      pSimulator->SetFollowCVars(s_bSpikeSavedFollow);
      plLog::Info("Networking: the lag spike is over.");
    }

    s_pSpikePeer = nullptr;
  }

  void AdminNetSpike(plStringView sArgs, plServerAdminReply& out_reply)
  {
    plHybridArray<plStringView, 2> args;
    sArgs.Split(false, args, " ", "\t");

    plUInt32 uiMs = 0;
    double fSeconds = 2.0;
    if (args.IsEmpty() || plConversionUtils::StringToUInt(args[0], uiMs).Failed() || uiMs == 0 || uiMs > 10000 ||
        (args.GetCount() > 1 && (plConversionUtils::StringToFloat(args[1], fSeconds).Failed() || fSeconds <= 0.0 || fSeconds > 60.0)))
    {
      out_reply.Fail("net.spike <ms> [seconds]: adds up to 10000 ms of one-way delay for up to 60 s (2 s by default).");
      return;
    }

    plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.Fail("This process has no session.");
      return;
    }

    PL_LOCK(pWorld->GetWriteMarker());
    plNetworkWorldModule* pModule = pWorld->GetModule<plNetworkWorldModule>();
    plNetworkSimulator* pSimulator = pModule != nullptr && pModule->GetPeer() != nullptr ? pModule->GetPeer()->GetSimulator() : nullptr;
    if (pSimulator == nullptr)
    {
      out_reply.Fail("This process has no session.");
      return;
    }

    // a spike on a spike extends it from the conditions before the first one
    if (s_pSpikePeer != pModule->GetPeer())
    {
      s_SpikeSaved = pSimulator->GetSettings();
      s_bSpikeSavedFollow = pSimulator->IsFollowingCVars();
      s_pSpikePeer = pModule->GetPeer();
    }

    plNetworkSimulationSettings spike = s_SpikeSaved;
    spike.m_bEnabled = true;
    spike.m_fLatencyMs += static_cast<float>(uiMs);
    pSimulator->SetSettings(spike);
    s_SpikeEnd = plTime::Now() + plTime::MakeFromSeconds(fSeconds);

    plStringBuilder sLine;
    sLine.SetFormat("lag spike: +{} ms for {} s", uiMs, plArgF(fSeconds, 1));
    out_reply.AddLine(sLine);
    plLog::Info("Networking: {}.", sLine);
  }

  void AdminNetDisconnect(plStringView sArgs, plServerAdminReply& out_reply)
  {
    PL_IGNORE_UNUSED(sArgs);

    plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.Fail("This process has no session.");
      return;
    }

    PL_LOCK(pWorld->GetWriteMarker());
    plNetworkWorldModule* pModule = pWorld->GetModule<plNetworkWorldModule>();
    if (pModule == nullptr || !pModule->IsClient() || pModule->GetPeer() == nullptr)
    {
      out_reply.Fail("Only a connected client can disconnect; the server uses net.kick.");
      return;
    }

    pModule->Stop(plNetworkDisconnectReason::ClientQuit);
    out_reply.AddLine("disconnected from the server");
    plLog::Info("Networking: disconnected from the server by the admin console.");
  }

  void AdminNetProfile(plStringView sArgs, plServerAdminReply& out_reply)
  {
#if PL_ENABLED(PL_NETWORK_PROFILER)
    plStringView sCommand = sArgs;
    plStringView sRest;
    if (const char* szSpace = sArgs.FindSubString(" "))
    {
      sCommand = plStringView(sArgs.GetStartPointer(), szSpace);
      sRest = plStringView(szSpace + 1, sArgs.GetEndPointer());
      sRest.Trim(" \t");
    }

    if (sCommand == "on" || sCommand == "off")
    {
      plNetworkProfiler::SetEnabled(sCommand == "on");
      out_reply.AddLine(sCommand == "on" ? "network profiler on" : "network profiler off (the capture so far is kept)");
      return;
    }

    const plWorld* pWorld = GetMainWorld();
    if (pWorld == nullptr)
    {
      out_reply.Fail("This process has no session.");
      return;
    }

    PL_LOCK(pWorld->GetReadMarker());
    const plNetworkWorldModule* pModule = GetModuleForReading(pWorld);
    const plNetworkPeer* pPeer = pModule != nullptr ? pModule->GetPeer() : nullptr;
    if (pPeer == nullptr)
    {
      out_reply.Fail("This process has no session.");
      return;
    }

    if (sCommand == "save")
    {
      if (sRest.IsEmpty())
      {
        out_reply.Fail("net.profile save <file.plNetCapture>");
        return;
      }

      if (plNetworkProfiler::SaveCapture(pPeer, sRest).Failed())
      {
        out_reply.Fail("Nothing was recorded yet, or the file cannot be written.");
        return;
      }

      out_reply.AddLine("saved the capture and its summary");
      return;
    }

    if (sCommand == "reset")
    {
      plNetworkProfiler::Reset(pPeer);
      out_reply.AddLine("capture cleared");
      return;
    }

    if (!sCommand.IsEmpty())
    {
      out_reply.Fail("net.profile [on|off|save <file>|reset]");
      return;
    }

    if (!plNetworkProfiler::IsEnabled())
    {
      out_reply.AddLine("network profiler off: net.profile on starts it");
      return;
    }

    plNetworkProfiler::ReadCapture(pPeer, [&](const plNetworkProfileCapture& capture)
      {
        const plNetworkProfileCapture::Totals totals = capture.GetTotals();
        plStringBuilder sLine;
        sLine.SetFormat("{} s recorded: sent {}, received {}, {} budget skips, round trip {} ms (max {})", plArgF(capture.GetDuration(), 1),
          plArgFileSize(totals.m_uiBytesSent), plArgFileSize(totals.m_uiBytesReceived), totals.m_uiBudgetSkips, plArgF(totals.m_fAverageRttMs, 1),
          plArgF(totals.m_fMaxRttMs, 1));
        out_reply.AddLine(sLine);

        plHybridArray<plNetworkProfileCapture::Total, 5> top;
        capture.GetTopEntries(5.0, false, 5, top);
        for (const plNetworkProfileCapture::Total& total : top)
        {
          const plNetworkProfileEntry& entry = capture.m_Entries[total.m_uiEntry];
          sLine.SetFormat("  {} B/s  {} {}{}{}", static_cast<plUInt64>(total.m_uiBytes / 5), plNetworkTrafficCategory::GetName(entry.m_Category), entry.m_sName,
            entry.m_sObject.IsEmpty() ? "" : " on ", entry.m_sObject);
          out_reply.AddLine(sLine);
        }
      });
#else
    PL_IGNORE_UNUSED(sArgs);
    out_reply.Fail("This build has no network profiler.");
#endif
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

#if PL_ENABLED(PL_NETWORK_PROFILER)
    if (plNetworkProfiler::IsEnabled() && pModule->GetPeer() != nullptr)
    {
      plStringBuilder sProfile;
      plNetworkProfiler::GetLiveSummaryJson(pModule->GetPeer(), sProfile);
      if (!sProfile.IsEmpty())
        inout_status.AddField("netProfile", sProfile);
    }
#endif
  }

  void RegisterAdmin()
  {
    plServerAdmin::RegisterCommand("net.status", "role, address, driver and connection count", plServerAdmin::CommandHandler(&AdminNetStatus));
    plServerAdmin::RegisterCommand("net.players", "connected clients with round trip and loss", plServerAdmin::CommandHandler(&AdminNetPlayers));
    plServerAdmin::RegisterCommand("net.kick", "<id>: disconnects a client", plServerAdmin::CommandHandler(&AdminNetKick));
    plServerAdmin::RegisterCommand("net.sim", "[preset|off]: shows or sets the simulated network conditions", plServerAdmin::CommandHandler(&AdminNetSim));
    plServerAdmin::RegisterCommand("net.spike", "<ms> [seconds]: adds delay for a moment, then restores the conditions", plServerAdmin::CommandHandler(&AdminNetSpike));
    plServerAdmin::RegisterCommand("net.disconnect", "a client leaves the session", plServerAdmin::CommandHandler(&AdminNetDisconnect));
    plServerAdmin::RegisterCommand("net.profile", "[on|off|save <file>|reset]: the network profiler's summary or control", plServerAdmin::CommandHandler(&AdminNetProfile));
    s_uiStatusProvider = plServerAdmin::AddStatusProvider(plServerAdmin::StatusProvider(&ProvideStatus));
  }

  void UnregisterAdmin()
  {
    plServerAdmin::UnregisterCommand("net.status");
    plServerAdmin::UnregisterCommand("net.players");
    plServerAdmin::UnregisterCommand("net.kick");
    plServerAdmin::UnregisterCommand("net.sim");
    plServerAdmin::UnregisterCommand("net.spike");
    plServerAdmin::UnregisterCommand("net.disconnect");
    plServerAdmin::UnregisterCommand("net.profile");
    s_pSpikePeer = nullptr;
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
    ApplyDedicatedOption();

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
    inout_config.m_bLoopbackOnly = !bPublic;

    const plInt32 iMaxPlayers = opt_MaxPlayers.GetOptionValue(plCommandLineOption::LogMode::AlwaysIfSpecified);
    if (iMaxPlayers > 0)
      inout_config.m_uiConnectionLimit = static_cast<plUInt16>(plMath::Min(iMaxPlayers, 0xFFFF));
  }
}

bool plNetworkCommandLine::StartSession(plWorld* pWorld)
{
  return TryStartSession(pWorld) == StartResult::Started;
}

void plNetworkCommandLine::StartAutomaticSession(plWorld& ref_world, plApplication& ref_app)
{
  const bool bRequiredListener = GetMode() == Mode::Host && !plRuntimeRole::GetProcessRoles().IsSet(plRuntimeRole::Client);
  if (TryStartSession(&ref_world) == StartResult::Failed && bRequiredListener)
  {
    // No game is reachable. Let the process manager see the failure instead of reporting a running scene forever.
    if (ref_app.GetReturnCode() == 0)
      ref_app.SetReturnCode(1);
    ref_app.RequestQuit();
  }
}

plNetworkCommandLine::StartResult plNetworkCommandLine::TryStartSession(plWorld* pWorld)
{
  const Mode mode = GetMode();
  if (mode == Mode::None || pWorld == nullptr)
    return StartResult::Skipped;

  PL_LOCK(pWorld->GetWriteMarker());

  plNetworkWorldModule* pModule = pWorld->GetOrCreateModule<plNetworkWorldModule>();
  if (pModule == nullptr)
  {
    plLog::Error("Networking: cannot start the requested session without a network world module.");
    return StartResult::Failed;
  }

  if (pModule->GetRole() != plNetworkRoleEnum::Undefined || pModule->GetPeer() != nullptr)
  {
    // the game started a session of its own
    return StartResult::Skipped;
  }

  plNetworkConfig config = pModule->GetNetworkConfig();
  ApplyOptions(config);

  plNetworkSession* pSession = pModule->GetSession();

  if (mode == Mode::Connect)
  {
    plLog::Info("Networking: joining {}:{} ({}).", config.m_sServerAddress, config.m_uiServerPort, config.GetDriverName());
    return pSession->JoinSession(config) ? StartResult::Started : StartResult::Failed;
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

  return bStarted ? StartResult::Started : StartResult::Failed;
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

  if (s_pSpikePeer != nullptr && plTime::Now() >= s_SpikeEnd)
  {
    plWorld* pWorld = GetMainWorld();
    if (pWorld != nullptr)
    {
      PL_LOCK(pWorld->GetWriteMarker());
      EndSpike(pWorld->GetModule<plNetworkWorldModule>());
    }
    s_pSpikePeer = nullptr;
  }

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
  plNetworkCommandLine::StartAutomaticSession(*pWorld, *pApp);
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Core_Implementation_NetworkCommandLine);
