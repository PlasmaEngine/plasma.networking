#include "NetworkTestPCH.h"

#include <Core/World/RuntimeRole.h>
#include <Foundation/Application/Application.h>
#include <Foundation/IO/MemoryStream.h>
#include <Foundation/Serialization/ReflectionSerializer.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <NetworkPlugin/Core/NetworkCommandLine.h>
#include <NetworkPlugin/Core/PlayScenario.h>
#include <TestFramework/Utilities/TestLogInterface.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

namespace
{
  struct ListenerTestApp : plApplication
  {
    ListenerTestApp() : plApplication("ListenerTest") {}
    Execution Run() override { return Execution::Quit; }
  };

  /// Replaces the process command line for one test block.
  struct CommandLineScope
  {
    explicit CommandLineScope(std::initializer_list<const char*> args)
    {
      plCommandLineUtils* pCmd = plCommandLineUtils::GetGlobalInstance();
      for (plUInt32 i = 0; i < pCmd->GetParameterCount(); ++i)
        m_Saved.PushBack(pCmd->GetParameter(i));

      plDynamicArray<plString> commands;
      for (const char* szArg : args)
        commands.PushBack(szArg);
      pCmd->SetCommandLine(commands);
    }

    ~CommandLineScope() { plCommandLineUtils::GetGlobalInstance()->SetCommandLine(m_Saved); }

    plDynamicArray<plString> m_Saved;
  };

  bool HasArguments(const plPlayScenarioLaunch& launch, plStringView sOption, plStringView sValue)
  {
    for (plUInt32 i = 0; i + 1 < launch.m_Arguments.GetCount(); ++i)
    {
      if (launch.m_Arguments[i] == sOption && launch.m_Arguments[i + 1] == sValue)
        return true;
    }
    return false;
  }

  plString Numbered(plStringView sPrefix, plUInt32 uiNumber)
  {
    plStringBuilder sName;
    sName.SetFormat("{}{}", sPrefix, uiNumber);
    return sName;
  }

  bool HasArgument(const plPlayScenarioLaunch& launch, plStringView sOption)
  {
    for (const plString& sArg : launch.m_Arguments)
    {
      if (sArg == sOption)
        return true;
    }
    return false;
  }
} // namespace

PL_CREATE_SIMPLE_TEST(Network, CommandLineSessions)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "No options")
  {
    CommandLineScope cmd({"-project", "Foo"});
    PL_TEST_BOOL(plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::None);

    plNetworkConfig config;
    plNetworkCommandLine::ApplyOptions(config);
    PL_TEST_STRING(config.m_sServerAddress, "127.0.0.1");
    PL_TEST_INT(config.m_uiServerPort, 7777);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Connect with port")
  {
    CommandLineScope cmd({"-net.connect", "10.1.2.3:4567"});
    PL_TEST_BOOL(plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Connect);

    plNetworkConfig config;
    plNetworkCommandLine::ApplyOptions(config);
    PL_TEST_STRING(config.m_sServerAddress, "10.1.2.3");
    PL_TEST_INT(config.m_uiServerPort, 4567);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Connect without port")
  {
    CommandLineScope cmd({"-net.connect", "game.example"});

    plNetworkConfig config;
    config.m_uiServerPort = 9100;
    plNetworkCommandLine::ApplyOptions(config);
    PL_TEST_STRING(config.m_sServerAddress, "game.example");
    PL_TEST_INT(config.m_uiServerPort, 9100);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Connect wins over host")
  {
    CommandLineScope cmd({"-net.host", "-net.connect", "127.0.0.1"});
    PL_TEST_BOOL(plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Connect);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Host on loopback")
  {
    CommandLineScope cmd({"-net.host", "9000", "-net.maxplayers", "8"});
    PL_TEST_BOOL(plNetworkCommandLine::GetMode() == plNetworkCommandLine::Mode::Host);

    plNetworkConfig config;
    config.m_sServerAddress = "any";
    plNetworkCommandLine::ApplyOptions(config);
    PL_TEST_INT(config.m_uiServerPort, 9000);
    PL_TEST_INT(config.m_uiConnectionLimit, 8);
#if PL_ENABLED(PL_COMPILE_FOR_DEVELOPMENT)
    PL_TEST_STRING(config.m_sServerAddress, "127.0.0.1");
    // without the flag the world module would take the default 127.0.0.1 as "not set" and bind every interface
    PL_TEST_BOOL(config.m_bLoopbackOnly);
#endif
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Host in public, default port")
  {
    CommandLineScope cmd({"-net.host", "-net.public"});

    plNetworkConfig config;
    config.m_uiServerPort = 7000;
    plNetworkCommandLine::ApplyOptions(config);
    PL_TEST_INT(config.m_uiServerPort, 7000);
    PL_TEST_STRING(config.m_sServerAddress, "any");
    PL_TEST_BOOL(!config.m_bLoopbackOnly);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Start a session from the command line")
  {
    NetworkEndpoint host;
    NetworkEndpoint client;

    {
      CommandLineScope cmd({"-net.host", "27951"});
      PL_TEST_BOOL(plNetworkCommandLine::StartSession(&host.m_World));
      PL_TEST_BOOL(host.m_pModule->IsHost());

      // a session that runs already is left alone
      PL_TEST_BOOL(!plNetworkCommandLine::StartSession(&host.m_World));
    }

    {
      CommandLineScope cmd({"-net.connect", "127.0.0.1:27951"});
      PL_TEST_BOOL(plNetworkCommandLine::StartSession(&client.m_World));
      PL_TEST_BOOL(client.m_pModule->IsClient());
    }

    const plTime deadline = plTime::Now() + plTime::MakeFromSeconds(10);
    while (!client.m_pModule->IsConnected() && plTime::Now() < deadline)
    {
      host.Pump();
      client.Pump();
      plThreadUtils::Sleep(plTime::MakeFromMilliseconds(5));
    }

    PL_TEST_BOOL(client.m_pModule->IsConnected());
    PL_TEST_BOOL(host.FindClient(client) != nullptr);

    {
      PL_LOCK(client.m_World.GetWriteMarker());
      client.m_pModule->Stop();
    }
    {
      PL_LOCK(host.m_World.GetWriteMarker());
      host.m_pModule->Stop();
    }
  }
}

PL_CREATE_SIMPLE_TEST(Network, RequiredListener)
{
  const auto previousRoles = plRuntimeRole::GetProcessRoles();
  PL_SCOPE_EXIT(plRuntimeRole::SetProcessRoles(previousRoles));
  plRuntimeRole::SetProcessRoles(plRuntimeRole::Server);
  NetworkEndpoint running, candidate;
  if (!PL_TEST_BOOL(running.StartAs(NetworkEndpoint::Role::Server, 0, true)))
    return;
  const plUInt16 uiPort = running.GetPort();
  plStringBuilder port;
  port.SetFormat("{}", uiPort);
  CommandLineScope cmd({"-net.host", port.GetData()});
  auto* pOriginalPeer = running.m_pModule->GetPeer();

  PL_TEST_BLOCK(plTestBlock::Enabled, "An existing game-owned server is left running")
  {
    ListenerTestApp app;
    plNetworkCommandLine::StartAutomaticSession(running.m_World, app);
    PL_TEST_BOOL(!app.WasQuitRequested());
    PL_TEST_INT(app.GetReturnCode(), 0);
    PL_TEST_BOOL(running.m_pModule->GetPeer() == pOriginalPeer);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Only the dedicated automatic host treats a failed bind as fatal")
  {
    plTestLogInterface log;
    plTestLogSystemScope logScope(&log);
    log.ExpectMessage("Failed to create host on port", plLogMsgType::ErrorMsg, 3);
    log.ExpectMessage("Networking: could not host", plLogMsgType::ErrorMsg, 3);
    log.ExpectMessage("Failed to create session (StartHost failed)", plLogMsgType::ErrorMsg);

    ListenerTestApp dedicated;
    plNetworkCommandLine::StartAutomaticSession(candidate.m_World, dedicated);
    PL_TEST_BOOL(dedicated.WasQuitRequested());
    PL_TEST_INT(dedicated.GetReturnCode(), 1);
    PL_TEST_BOOL(candidate.m_pModule->GetPeer() == nullptr);

    ListenerTestApp priorFailure;
    priorFailure.SetReturnCode(7);
    plNetworkCommandLine::StartAutomaticSession(candidate.m_World, priorFailure);
    PL_TEST_BOOL(priorFailure.WasQuitRequested());
    PL_TEST_INT(priorFailure.GetReturnCode(), 7);

    plRuntimeRole::SetProcessRoles(plRuntimeRole::Both);
    ListenerTestApp listenServer;
    plNetworkCommandLine::StartAutomaticSession(candidate.m_World, listenServer);
    PL_TEST_BOOL(!listenServer.WasQuitRequested());
    PL_TEST_INT(listenServer.GetReturnCode(), 0);
    PL_TEST_BOOL(candidate.m_pModule->GetPeer() == nullptr);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The released port can host a dedicated session")
  {
    plRuntimeRole::SetProcessRoles(plRuntimeRole::Server);
    running.Stop();
    ListenerTestApp app;
    plNetworkCommandLine::StartAutomaticSession(candidate.m_World, app);
    PL_TEST_BOOL(!app.WasQuitRequested());
    PL_TEST_INT(app.GetReturnCode(), 0);
    PL_TEST_BOOL(candidate.m_pModule->IsServer());
    if (PL_TEST_BOOL(candidate.m_pModule->GetPeer() != nullptr))
      PL_TEST_INT(candidate.GetPort(), uiPort);
  }
}

PL_CREATE_SIMPLE_TEST(Network, PlayScenario)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Templates are valid")
  {
    plStringBuilder sProblem;
    for (auto mode : {plPlayScenarioDesc::Mode::Solo, plPlayScenarioDesc::Mode::ListenServer, plPlayScenarioDesc::Mode::DedicatedServer})
    {
      // every client count, including more than the windows allow: the template keeps to the limit
      for (plUInt32 uiClients = 0; uiClients <= plPlayScenarioDesc::MaxWindows + 1; ++uiClients)
      {
        plPlayScenarioDesc desc;
        plPlayScenarioDesc::MakeTemplate(mode, uiClients, desc);
        PL_TEST_BOOL(desc.Validate(sProblem).Succeeded());
        PL_TEST_INT(desc.m_Instances.GetCount(), 1 + plMath::Min(uiClients, plPlayScenarioDesc::GetMaxClients(mode)));
        PL_TEST_BOOL(desc.m_Instances[0].m_Role == (mode == plPlayScenarioDesc::Mode::DedicatedServer ? plPlayScenarioRole::DedicatedServer : plPlayScenarioRole::ListenServer));
      }
    }

    PL_TEST_INT(plPlayScenarioDesc::GetMaxClients(plPlayScenarioDesc::Mode::Solo), 0);
    PL_TEST_INT(plPlayScenarioDesc::GetMaxClients(plPlayScenarioDesc::Mode::ListenServer), plPlayScenarioDesc::MaxWindows - 1);
    PL_TEST_INT(plPlayScenarioDesc::GetMaxClients(plPlayScenarioDesc::Mode::DedicatedServer), plPlayScenarioDesc::MaxWindows);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Limits")
  {
    plStringBuilder sProblem;
    auto add = [](plPlayScenarioDesc& desc, plStringView sName, plPlayScenarioRole::Enum role)
    {
      plPlayScenarioInstance& instance = desc.m_Instances.ExpandAndGetRef();
      instance.m_sName = sName;
      instance.m_Role = role;
    };

    {
      plPlayScenarioDesc desc;
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "A", plPlayScenarioRole::DedicatedServer);
      add(desc, "B", plPlayScenarioRole::ListenServer);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "C", plPlayScenarioRole::Client);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "Server", plPlayScenarioRole::DedicatedServer);
      add(desc, "Same", plPlayScenarioRole::Client);
      add(desc, "same", plPlayScenarioRole::Client);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "Server", plPlayScenarioRole::DedicatedServer);
      add(desc, "a b", plPlayScenarioRole::Client);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "Host", plPlayScenarioRole::ListenServer);
      for (plUInt32 i = 0; i < plPlayScenarioDesc::MaxWindows - 1; ++i)
        add(desc, Numbered("Client", i), plPlayScenarioRole::Client);
      PL_TEST_BOOL(desc.Validate(sProblem).Succeeded());

      add(desc, "OneTooMany", plPlayScenarioRole::Client);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
    {
      plPlayScenarioDesc desc;
      add(desc, "Server", plPlayScenarioRole::DedicatedServer);
      for (plUInt32 i = 0; i < 4; ++i)
        add(desc, Numbered("Client", i), plPlayScenarioRole::Client);
      for (plUInt32 i = 0; i < 16; ++i)
        add(desc, Numbered("Bot", i), plPlayScenarioRole::HeadlessClient);
      PL_TEST_BOOL(desc.Validate(sProblem).Succeeded());

      add(desc, "Bot16", plPlayScenarioRole::HeadlessClient);
      PL_TEST_BOOL(desc.Validate(sProblem).Failed());
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Command lines")
  {
    plPlayScenarioDesc desc;
    plPlayScenarioDesc::MakeTemplate(plPlayScenarioDesc::Mode::DedicatedServer, 2, desc);
    desc.m_uiPort = 7790;
    desc.m_uiMaxPlayers = 12;
    desc.m_sDriver = "TestDriver";
    desc.m_Instances[1].m_Conditions = plPlayScenarioConditions::Mobile4G;
    desc.m_Instances[2].m_iWindowSlot = 0;
    desc.m_Instances[2].m_sArguments = "-foo \"a b\" -bar";

    plPlayScenarioInstance& bot = desc.m_Instances.ExpandAndGetRef();
    bot.m_sName = "Bot";
    bot.m_Role = plPlayScenarioRole::HeadlessClient;

    plPlayScenarioLaunchContext context;
    context.m_sProjectDirectory = "C:/Game";
    context.m_sScene = "AssetCache/Common/Level.plObjectGraph";
    context.m_sStatusDirectory = "C:/Temp/Scenario";
    context.m_CommonArguments.PushBack("-profile");
    context.m_CommonArguments.PushBack("PC");

    plDynamicArray<plPlayScenarioLaunch> launches;
    plStringBuilder sProblem;
    PL_TEST_BOOL(plPlayScenario::BuildLaunches(desc, context, launches, sProblem).Succeeded());
    PL_TEST_INT(launches.GetCount(), 4);

    const plPlayScenarioLaunch& server = launches[0];
    PL_TEST_STRING(server.m_sExecutable, "PlasmaServer");
    PL_TEST_BOOL(server.m_bIsServer);
    PL_TEST_BOOL(!server.m_bWindowed);
    PL_TEST_BOOL(HasArguments(server, "-net.host", "7790"));
    PL_TEST_BOOL(HasArguments(server, "-net.maxplayers", "12"));
    PL_TEST_BOOL(HasArguments(server, "-project", "C:/Game"));
    PL_TEST_BOOL(HasArguments(server, "-scene", "AssetCache/Common/Level.plObjectGraph"));
    PL_TEST_BOOL(HasArguments(server, "-instance", "Server"));
    PL_TEST_BOOL(HasArguments(server, "-statusfile", "C:/Temp/Scenario/Server.json"));
    PL_TEST_BOOL(HasArguments(server, "-Networking.Driver", "TestDriver"));
    PL_TEST_BOOL(HasArguments(server, "-profile", "PC"));
    PL_TEST_STRING(server.m_sStatusFile, "C:/Temp/Scenario/Server.json");

    const plPlayScenarioLaunch& client1 = launches[1];
    PL_TEST_STRING(client1.m_sExecutable, "Player");
    PL_TEST_BOOL(client1.m_bWindowed);
    PL_TEST_BOOL(HasArguments(client1, "-net.connect", "127.0.0.1:7790"));
    PL_TEST_BOOL(HasArguments(client1, "-net_sim_preset", "mobile4g"));
    PL_TEST_BOOL(!HasArgument(client1, "-net.host"));
    PL_TEST_INT(client1.m_iWindowSlot, 1); // slot 0 was claimed by Client2

    const plPlayScenarioLaunch& client2 = launches[2];
    PL_TEST_INT(client2.m_iWindowSlot, 0);
    PL_TEST_BOOL(HasArguments(client2, "-foo", "a b"));
    PL_TEST_BOOL(HasArgument(client2, "-bar"));
    PL_TEST_BOOL(!HasArgument(client2, "-net_sim_preset"));

    const plPlayScenarioLaunch& botLaunch = launches[3];
    PL_TEST_STRING(botLaunch.m_sExecutable, "Player");
    PL_TEST_BOOL(!botLaunch.m_bWindowed);
    PL_TEST_INT(botLaunch.m_iWindowSlot, -1);
    PL_TEST_BOOL(HasArgument(botLaunch, "-headless"));

    // an engine without PlasmaServer: the Player runs the same server
    PL_TEST_BOOL(!HasArgument(server, "-net.dedicated"));
    plPlayScenarioLaunch inPlayer = server;
    plPlayScenario::RunServerInPlayer(inPlayer);
    PL_TEST_STRING(inPlayer.m_sExecutable, "Player");
    PL_TEST_BOOL(inPlayer.m_bIsServer);
    PL_TEST_BOOL(!inPlayer.m_bWindowed);
    PL_TEST_BOOL(HasArgument(inPlayer, "-headless"));
    PL_TEST_BOOL(HasArgument(inPlayer, "-net.dedicated"));
    PL_TEST_INT(inPlayer.m_Arguments.GetCount(), server.m_Arguments.GetCount() + 2);
    PL_TEST_BOOL(HasArguments(inPlayer, "-net.host", "7790"));
    PL_TEST_BOOL(HasArguments(inPlayer, "-statusfile", "C:/Temp/Scenario/Server.json"));
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Round trip")
  {
    plPlayScenarioDesc desc;
    plPlayScenarioDesc::MakeTemplate(plPlayScenarioDesc::Mode::DedicatedServer, 2, desc);
    desc.m_uiPort = 8123;
    desc.m_sDriver = "Steam";
    desc.m_Instances[2].m_Conditions = plPlayScenarioConditions::Bad;
    desc.m_Instances[2].m_sArguments = "-x 1";
    desc.m_Instances[2].m_iWindowSlot = 3;

    plDefaultMemoryStreamStorage storage;
    plMemoryStreamWriter writer(&storage);
    plReflectionSerializer::WriteObjectToDDL(writer, plGetStaticRTTI<plPlayScenarioDesc>(), &desc);

    plPlayScenarioDesc read;
    plMemoryStreamReader reader(&storage);
    plReflectionSerializer::ReadObjectPropertiesFromDDL(reader, *plGetStaticRTTI<plPlayScenarioDesc>(), &read);

    PL_TEST_INT(read.m_uiPort, 8123);
    PL_TEST_STRING(read.m_sDriver, "Steam");
    PL_TEST_INT(read.m_Instances.GetCount(), 3);
    PL_TEST_STRING(read.m_Instances[0].m_sName, "Server");
    PL_TEST_BOOL(read.m_Instances[0].m_Role == plPlayScenarioRole::DedicatedServer);
    PL_TEST_BOOL(read.m_Instances[2].m_Conditions == plPlayScenarioConditions::Bad);
    PL_TEST_STRING(read.m_Instances[2].m_sArguments, "-x 1");
    PL_TEST_INT(read.m_Instances[2].m_iWindowSlot, 3);
  }
}
