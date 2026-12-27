#pragma once

#include <NetworkPlugin/NetworkPluginDLL.h>

struct plNetworkConfig;
class plApplication;
class plWorld;

/// \brief Starts a session from the command line, so a server and its clients can be launched without game code.
///
/// - `-net.host [port]` hosts on the main world as soon as its scene is up: a dedicated server (PlasmaServer, Player
///   -headless -net.dedicated) runs a server, any other process a listen server (host with a local player).
/// - `-net.dedicated` makes a Player that runs with `-headless` a dedicated server, as PlasmaServer is: it has no local
///   player and leaves client content out of the scenes it loads.
/// - `-net.connect <address[:port]>` joins a session. The process then runs as a client only: content marked ServerOnly
///   is left out of the scenes it loads.
/// - `-net.maxplayers <n>` limits the connections of a host.
/// - `-net.public` binds a host to every network. Without it a development build binds to 127.0.0.1, so local play
///   triggers no firewall prompt; Shipping builds always bind to every network.
///
/// The driver is chosen as usual (Networking.Driver CVar, the config's Driver, its driver type), so `-Networking.Driver
/// Steam` picks another one. Network conditions come from the net_sim_* CVars (`-net_sim_preset mobile4g`).
///
/// Games that start their own sessions pass none of these options, or call SetAutoStartEnabled(false).
class PL_NETWORKPLUGIN_DLL plNetworkCommandLine
{
public:
  enum class Mode : plUInt8
  {
    None,
    Host,
    Connect,
  };

  /// \brief What the command line asks for.
  static Mode GetMode();

  /// \brief Writes the address, port and connection limit from the command line into the config.
  static void ApplyOptions(plNetworkConfig& inout_config);

  /// \brief Starts the session the command line asks for on this world, if its network module is still offline.
  /// Returns false when nothing was started.
  static bool StartSession(plWorld* pWorld);

  /// \brief The main-world startup path. A dedicated process that cannot satisfy -net.host exits with an error.
  /// An existing game session is left alone. Manual StartSession callers retain control over failure handling.
  static void StartAutomaticSession(plWorld& ref_world, plApplication& ref_app);

  /// \brief Turns the automatic start on the main world off (or back on).
  static void SetAutoStartEnabled(bool bEnabled);
  static bool IsAutoStartEnabled();

private:
  enum class StartResult : plUInt8
  {
    Skipped,
    Started,
    Failed,
  };

  static StartResult TryStartSession(plWorld* pWorld);
};
