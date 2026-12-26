#pragma once

#include <NetworkPlugin/NetworkPluginDLL.h>

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Reflection/Reflection.h>
#include <Foundation/Strings/String.h>

/// \brief What one process of a Play Scenario runs as.
struct plPlayScenarioRole
{
  using StorageType = plUInt8;

  enum Enum : plUInt8
  {
    DedicatedServer, ///< PlasmaServer, or a headless Player where it is missing: no window, no player.
    ListenServer,    ///< A windowed Player that hosts and plays.
    Client,          ///< A windowed Player that joins.
    HeadlessClient,  ///< Player -headless that joins: a bot or load client without a window.
    Default = Client
  };
};

PL_DECLARE_REFLECTABLE_TYPE(PL_NETWORKPLUGIN_DLL, plPlayScenarioRole);

/// \brief The simulated network conditions of one process; the names of the net_sim_preset CVar.
struct plPlayScenarioConditions
{
  using StorageType = plUInt8;

  enum Enum : plUInt8
  {
    None,
    LAN,
    Broadband,
    Mobile4G,
    Mobile3G,
    Satellite,
    Bad,
    Default = None
  };

  /// \brief The value of the net_sim_preset CVar for these conditions.
  static plStringView GetPresetName(Enum conditions);
};

PL_DECLARE_REFLECTABLE_TYPE(PL_NETWORKPLUGIN_DLL, plPlayScenarioConditions);

/// \brief One process of a Play Scenario.
struct PL_NETWORKPLUGIN_DLL plPlayScenarioInstance
{
  /// Shown in the instance strip and the log, passed as -instance (logs, caches and saves of the process go under it).
  plString m_sName;
  plEnum<plPlayScenarioRole> m_Role;
  plEnum<plPlayScenarioConditions> m_Conditions;

  /// More command line arguments, for example "-Networking.Driver Steam" or "-net_sim_latency 80".
  plString m_sArguments;

  /// The tile a window goes to, counted left to right and top to bottom; -1 takes the next free one.
  plInt32 m_iWindowSlot = -1;
};

PL_DECLARE_REFLECTABLE_TYPE(PL_NETWORKPLUGIN_DLL, plPlayScenarioInstance);

/// \brief A set of processes the editor starts together to play a scene as server and clients.
struct PL_NETWORKPLUGIN_DLL plPlayScenarioDesc
{
  /// The limits of one scenario: one server, 64 windows (a listen server counts as one) and sixteen headless clients.
  /// The window limit only guards against a typo starting hundreds of Players; the tiles shrink to fit any count.
  static constexpr plUInt32 MaxServers = 1;
  static constexpr plUInt32 MaxWindows = 64;
  static constexpr plUInt32 MaxHeadlessClients = 16;

  /// \brief What the built-in scenarios host on; the number of clients is chosen separately.
  enum class Mode : plUInt8
  {
    Solo,            ///< One listen server and nobody else.
    ListenServer,    ///< A listen server and windowed clients.
    DedicatedServer, ///< A dedicated server and windowed clients.
  };

  /// \brief A built-in scenario: the mode's server and uiClients windowed clients, at most GetMaxClients(mode).
  static void MakeTemplate(Mode mode, plUInt32 uiClients, plPlayScenarioDesc& out_desc);

  /// \brief The most windowed clients a mode can have: the window limit, less the listen server's own window, and none
  /// for Solo.
  static plUInt32 GetMaxClients(Mode mode);

  /// \brief One server at most, the window and headless limits, unique names, a server when there are clients.
  plResult Validate(plStringBuilder& out_sProblem) const;

  /// The game port the server listens on; clients connect to 127.0.0.1 on it.
  plUInt16 m_uiPort = 7777;

  /// The server's connection limit; 0 keeps the project's.
  plUInt16 m_uiMaxPlayers = 0;

  /// The network driver of every process (Networking.Driver); empty keeps the project's.
  plString m_sDriver;

  /// Windows are laid out side by side over the chosen monitor.
  bool m_bTileWindows = true;
  plUInt8 m_uiMonitor = 0;

  plDynamicArray<plPlayScenarioInstance> m_Instances;
};

PL_DECLARE_REFLECTABLE_TYPE(PL_NETWORKPLUGIN_DLL, plPlayScenarioDesc);

/// \brief The command line of one process of a scenario.
struct PL_NETWORKPLUGIN_DLL plPlayScenarioLaunch
{
  plString m_sInstanceName;
  plString m_sExecutable; ///< "PlasmaServer" or "Player", without extension.
  plDynamicArray<plString> m_Arguments;
  plString m_sStatusFile;
  plEnum<plPlayScenarioRole> m_Role;
  bool m_bIsServer = false;
  bool m_bWindowed = false;
  plInt32 m_iWindowSlot = -1; ///< Resolved: every windowed process has its own slot.
};

/// \brief What the processes of a scenario share.
struct PL_NETWORKPLUGIN_DLL plPlayScenarioLaunchContext
{
  plString m_sProjectDirectory;
  plString m_sScene;           ///< As Player's -scene takes it.
  plString m_sStatusDirectory; ///< Each process writes <name>.json there.
  plDynamicArray<plString> m_CommonArguments; ///< Appended to every process (-profile, ...).
};

/// \brief Turns a scenario into the command lines of its processes, server first. Used by the editor and by tests.
class PL_NETWORKPLUGIN_DLL plPlayScenario
{
public:
  static plResult BuildLaunches(const plPlayScenarioDesc& desc, const plPlayScenarioLaunchContext& context, plDynamicArray<plPlayScenarioLaunch>& out_launches, plStringBuilder& out_sProblem);

  /// \brief Splits extra arguments at spaces; double quotes keep spaces in one argument.
  static void SplitArguments(plStringView sArguments, plDynamicArray<plString>& inout_arguments);

  /// \brief Lets the Player run a dedicated server's process, for an engine that has no PlasmaServer. It opens no window
  /// and uses no GPU either.
  static void RunServerInPlayer(plPlayScenarioLaunch& inout_launch);
};
