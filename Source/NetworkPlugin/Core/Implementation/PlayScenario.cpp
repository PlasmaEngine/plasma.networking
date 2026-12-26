#include "NetworkPluginPCH.h"

#include <Foundation/Containers/Set.h>
#include <NetworkPlugin/Core/PlayScenario.h>

// clang-format off
PL_BEGIN_STATIC_REFLECTED_ENUM(plPlayScenarioRole, 1)
  PL_ENUM_CONSTANTS(plPlayScenarioRole::DedicatedServer, plPlayScenarioRole::ListenServer, plPlayScenarioRole::Client, plPlayScenarioRole::HeadlessClient)
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_ENUM(plPlayScenarioConditions, 1)
  PL_ENUM_CONSTANTS(plPlayScenarioConditions::None, plPlayScenarioConditions::LAN, plPlayScenarioConditions::Broadband, plPlayScenarioConditions::Mobile4G)
  PL_ENUM_CONSTANTS(plPlayScenarioConditions::Mobile3G, plPlayScenarioConditions::Satellite, plPlayScenarioConditions::Bad)
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_TYPE(plPlayScenarioInstance, plNoBase, 1, plRTTIDefaultAllocator<plPlayScenarioInstance>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("Name", m_sName),
    PL_ENUM_MEMBER_PROPERTY("Role", plPlayScenarioRole, m_Role),
    PL_ENUM_MEMBER_PROPERTY("Conditions", plPlayScenarioConditions, m_Conditions),
    PL_MEMBER_PROPERTY("Arguments", m_sArguments),
    PL_MEMBER_PROPERTY("WindowSlot", m_iWindowSlot)->AddAttributes(new plDefaultValueAttribute(-1), new plClampValueAttribute(-1, static_cast<plInt32>(plPlayScenarioDesc::MaxWindows) - 1)),
  }
  PL_END_PROPERTIES;
}
PL_END_STATIC_REFLECTED_TYPE;

PL_BEGIN_STATIC_REFLECTED_TYPE(plPlayScenarioDesc, plNoBase, 1, plRTTIDefaultAllocator<plPlayScenarioDesc>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("Port", m_uiPort)->AddAttributes(new plDefaultValueAttribute(7777), new plClampValueAttribute(1, 65535)),
    PL_MEMBER_PROPERTY("MaxPlayers", m_uiMaxPlayers),
    PL_MEMBER_PROPERTY("Driver", m_sDriver),
    PL_MEMBER_PROPERTY("TileWindows", m_bTileWindows)->AddAttributes(new plDefaultValueAttribute(true)),
    PL_MEMBER_PROPERTY("Monitor", m_uiMonitor),
    PL_ARRAY_MEMBER_PROPERTY("Instances", m_Instances),
  }
  PL_END_PROPERTIES;
}
PL_END_STATIC_REFLECTED_TYPE;
// clang-format on

plStringView plPlayScenarioConditions::GetPresetName(Enum conditions)
{
  switch (conditions)
  {
    case LAN:
      return "lan";
    case Broadband:
      return "broadband";
    case Mobile4G:
      return "mobile4g";
    case Mobile3G:
      return "mobile3g";
    case Satellite:
      return "satellite";
    case Bad:
      return "bad";
    default:
      return "none";
  }
}

void plPlayScenarioDesc::MakeTemplate(Mode mode, plUInt32 uiClients, plPlayScenarioDesc& out_desc)
{
  out_desc = plPlayScenarioDesc();

  auto add = [&](plStringView sName, plPlayScenarioRole::Enum role)
  {
    plPlayScenarioInstance& instance = out_desc.m_Instances.ExpandAndGetRef();
    instance.m_sName = sName;
    instance.m_Role = role;
  };

  if (mode == Mode::DedicatedServer)
    add("Server", plPlayScenarioRole::DedicatedServer);
  else
    add("Host", plPlayScenarioRole::ListenServer);

  uiClients = plMath::Min(uiClients, GetMaxClients(mode));
  plStringBuilder sName;
  for (plUInt32 i = 1; i <= uiClients; ++i)
  {
    sName.SetFormat("Client{}", i);
    add(sName, plPlayScenarioRole::Client);
  }
}

plUInt32 plPlayScenarioDesc::GetMaxClients(Mode mode)
{
  switch (mode)
  {
    case Mode::Solo:
      return 0;
    case Mode::ListenServer:
      return MaxWindows - 1;
    case Mode::DedicatedServer:
      return MaxWindows;
  }
  return 0;
}

plResult plPlayScenarioDesc::Validate(plStringBuilder& out_sProblem) const
{
  out_sProblem.Clear();

  plUInt32 uiServers = 0;
  plUInt32 uiWindows = 0;
  plUInt32 uiHeadless = 0;
  plUInt32 uiClients = 0;
  plSet<plString> names;

  for (const plPlayScenarioInstance& instance : m_Instances)
  {
    if (instance.m_sName.IsEmpty())
    {
      out_sProblem = "Every instance needs a name.";
      return PL_FAILURE;
    }

    for (auto it = instance.m_sName.GetIteratorFront(); it.IsValid(); ++it)
    {
      const plUInt32 c = it.GetCharacter();
      const bool bAllowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
      if (!bAllowed)
      {
        out_sProblem.SetFormat("The instance name '{}' may only use letters, digits, '-' and '_' (it names folders and files).", instance.m_sName);
        return PL_FAILURE;
      }
    }

    plStringBuilder sLower = instance.m_sName;
    sLower.ToLower();
    if (names.Contains(sLower))
    {
      out_sProblem.SetFormat("Two instances are called '{}'.", instance.m_sName);
      return PL_FAILURE;
    }
    names.Insert(sLower);

    switch (instance.m_Role)
    {
      case plPlayScenarioRole::DedicatedServer:
        ++uiServers;
        break;
      case plPlayScenarioRole::ListenServer:
        ++uiServers;
        ++uiWindows;
        break;
      case plPlayScenarioRole::Client:
        ++uiClients;
        ++uiWindows;
        break;
      case plPlayScenarioRole::HeadlessClient:
        ++uiClients;
        ++uiHeadless;
        break;
    }
  }

  if (m_Instances.IsEmpty())
    out_sProblem = "The scenario has no instances.";
  else if (uiServers > MaxServers)
    out_sProblem.SetFormat("A scenario has one server (dedicated or listen); this one has {}.", uiServers);
  else if (uiClients > 0 && uiServers == 0)
    out_sProblem = "The clients have no server to join: add a dedicated or listen server.";
  else if (uiWindows > MaxWindows)
    out_sProblem.SetFormat("At most {} windows (listen server and clients); this scenario opens {}.", MaxWindows, uiWindows);
  else if (uiHeadless > MaxHeadlessClients)
    out_sProblem.SetFormat("At most {} headless clients; this scenario starts {}.", MaxHeadlessClients, uiHeadless);

  return out_sProblem.IsEmpty() ? PL_SUCCESS : PL_FAILURE;
}

void plPlayScenario::SplitArguments(plStringView sArguments, plDynamicArray<plString>& inout_arguments)
{
  plStringBuilder sCurrent;
  bool bQuoted = false;
  bool bHasArgument = false;

  for (auto it = sArguments.GetIteratorFront(); it.IsValid(); ++it)
  {
    const plUInt32 c = it.GetCharacter();
    if (c == '"')
    {
      bQuoted = !bQuoted;
      bHasArgument = true;
    }
    else if ((c == ' ' || c == '\t') && !bQuoted)
    {
      if (bHasArgument)
        inout_arguments.PushBack(sCurrent);

      sCurrent.Clear();
      bHasArgument = false;
    }
    else
    {
      sCurrent.Append(c);
      bHasArgument = true;
    }
  }

  if (bHasArgument)
    inout_arguments.PushBack(sCurrent);
}

void plPlayScenario::RunServerInPlayer(plPlayScenarioLaunch& inout_launch)
{
  PL_ASSERT_DEV(inout_launch.m_Role == plPlayScenarioRole::DedicatedServer, "Only a dedicated server can move to the Player.");

  inout_launch.m_sExecutable = "Player";
  inout_launch.m_Arguments.PushBack("-headless");
  inout_launch.m_Arguments.PushBack("-net.dedicated");
}

plResult plPlayScenario::BuildLaunches(const plPlayScenarioDesc& desc, const plPlayScenarioLaunchContext& context, plDynamicArray<plPlayScenarioLaunch>& out_launches, plStringBuilder& out_sProblem)
{
  out_launches.Clear();
  PL_SUCCEED_OR_RETURN(desc.Validate(out_sProblem));

  // window slots the scenario names explicitly are taken first
  bool slotTaken[plPlayScenarioDesc::MaxWindows] = {};
  for (const plPlayScenarioInstance& instance : desc.m_Instances)
  {
    if (instance.m_iWindowSlot >= 0 && instance.m_iWindowSlot < static_cast<plInt32>(plPlayScenarioDesc::MaxWindows))
      slotTaken[instance.m_iWindowSlot] = true;
  }

  plStringBuilder sTemp;

  // the server first: the editor starts the clients once it listens
  for (plUInt32 uiPass = 0; uiPass < 2; ++uiPass)
  {
    for (const plPlayScenarioInstance& instance : desc.m_Instances)
    {
      const bool bServer = instance.m_Role == plPlayScenarioRole::DedicatedServer || instance.m_Role == plPlayScenarioRole::ListenServer;
      if (bServer != (uiPass == 0))
        continue;

      plPlayScenarioLaunch& launch = out_launches.ExpandAndGetRef();
      launch.m_sInstanceName = instance.m_sName;
      launch.m_Role = instance.m_Role;
      launch.m_bIsServer = bServer;
      launch.m_bWindowed = instance.m_Role == plPlayScenarioRole::ListenServer || instance.m_Role == plPlayScenarioRole::Client;
      launch.m_sExecutable = instance.m_Role == plPlayScenarioRole::DedicatedServer ? "PlasmaServer" : "Player";

      if (launch.m_bWindowed)
      {
        launch.m_iWindowSlot = instance.m_iWindowSlot;
        if (launch.m_iWindowSlot < 0 || launch.m_iWindowSlot >= static_cast<plInt32>(plPlayScenarioDesc::MaxWindows))
        {
          for (plUInt32 i = 0; i < plPlayScenarioDesc::MaxWindows; ++i)
          {
            if (!slotTaken[i])
            {
              slotTaken[i] = true;
              launch.m_iWindowSlot = static_cast<plInt32>(i);
              break;
            }
          }
        }
      }

      auto& args = launch.m_Arguments;
      args.PushBack("-project");
      args.PushBack(context.m_sProjectDirectory);

      if (!context.m_sScene.IsEmpty())
      {
        args.PushBack("-scene");
        args.PushBack(context.m_sScene);
      }

      args.PushBack("-instance");
      args.PushBack(instance.m_sName);

      if (instance.m_Role == plPlayScenarioRole::HeadlessClient)
        args.PushBack("-headless");

      if (!context.m_sStatusDirectory.IsEmpty())
      {
        sTemp.Set(context.m_sStatusDirectory, "/", instance.m_sName, ".json");
        sTemp.MakeCleanPath();
        launch.m_sStatusFile = sTemp;
        args.PushBack("-statusfile");
        args.PushBack(sTemp);
      }

      if (bServer)
      {
        args.PushBack("-net.host");
        sTemp.SetFormat("{}", desc.m_uiPort);
        args.PushBack(sTemp);

        if (desc.m_uiMaxPlayers > 0)
        {
          args.PushBack("-net.maxplayers");
          sTemp.SetFormat("{}", desc.m_uiMaxPlayers);
          args.PushBack(sTemp);
        }
      }
      else
      {
        args.PushBack("-net.connect");
        sTemp.SetFormat("127.0.0.1:{}", desc.m_uiPort);
        args.PushBack(sTemp);
      }

      if (!desc.m_sDriver.IsEmpty())
      {
        args.PushBack("-Networking.Driver");
        args.PushBack(desc.m_sDriver);
      }

      if (instance.m_Conditions != plPlayScenarioConditions::None)
      {
        args.PushBack("-net_sim_preset");
        args.PushBack(plPlayScenarioConditions::GetPresetName(instance.m_Conditions));
      }

      for (const plString& sArg : context.m_CommonArguments)
        args.PushBack(sArg);

      SplitArguments(instance.m_sArguments, args);
    }
  }

  return PL_SUCCESS;
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Core_Implementation_PlayScenario);
