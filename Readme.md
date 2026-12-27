# plasma.networking

Multiplayer networking for PlasmaEngine — client/server sessions, replicated components and property
replication. Moved out of the engine tree to be built and distributed as a package.

Published as [`plasma.networking`](https://plasmaengine.github.io/PlasmaPackages/index.plPackageIndex)
in the Plasma package registry.

Running a server and several clients side by side (command-line sessions, Play Scenarios, the admin commands and the
network profiler) is described in [Docs/MultiplayerDevLoop.md](Docs/MultiplayerDevLoop.md).

## Layout

```
Package.plPackage           the manifest - identity, compatibility, components
NetworkPlugin.plPluginBundle legacy descriptor, kept until the engine reads manifests directly
Source/
  NetworkPlugin/            runtime -> plNetworkPlugin
  EditorPluginNetworking/   editor  -> plEditorPluginNetworking
EditorIcons/                editor icons, registered as an icon folder by the editor plugin
Tests/                      the network test suite, moved here with the code it exercises, and the multiplayer smoke test
Docs/                       manual pages
Configs/                    build rules for building against an installed engine SDK
Branding/                   icon and banner
```

## Nothing is vendored

Both of this plugin's third-party dependencies stay in the engine:

- **enet** — `TelemetryModule` depends on `EnetModule` and is linked into `plCore.dll`, so enet
  symbols are exported from `plCore.dll`. An earlier attempt to vendor a copy here linked two of
  everything and failed with `LNK2005` on every `enet_*` symbol. The headers are reachable through
  the SDK's `Code/ThirdParty` root, so all this package adds is the feature define.
- **Jolt** — a template default that stays in the engine. This package reads its headers out of the
  SDK and links `plJoltPlugin.lib`, exactly as the in-engine build did. `BUILDSYSTEM_ENABLE_JOLT_SUPPORT`
  and `JPH_DEBUG_RENDERER` are restated here because they are part of the binary interface:
  `JPH_DEBUG_RENDERER` changes the layout of Jolt's types.

## Dependencies

None resolvable through the registry. The bundle declares `RequiredPlugins{"Jolt"}`, and unlike
`AudioSystem` that really is a plugin rather than an engine module — but it is not a package, so
there is nothing to resolve. If Jolt is ever packaged, this manifest gains a `Requires` line.

## Platform transport and lobbies

Sessions can ride on a platform backend's relay/P2P transport instead of ENet sockets, and be found
through platform lobbies. Both need a platform backend package (Steam, EOS, ...) that provides
`plPlatformTransport` and lobby support through `plPlatformServices`; without one the `Platform`
driver logs a warning and the peer falls back to ENet.

`plNetworkConfig` gains four fields: `m_sLobbyId`, `m_bCreatePlatformLobby`, `m_uiLobbyMaxMembers`
(0 = connection limit) and `m_bLobbyPublic`. `plDriverTypeEnum::Platform` selects the transport
driver; its server address is a user, written as `user:steam:7656...`, `steam:7656...` or a bare
native id of the active backend. The port is ignored.

Host:

```cpp
plNetworkConfig config;
config.m_DriverType = plDriverTypeEnum::Platform;
config.m_bCreatePlatformLobby = true;
config.m_uiConnectionLimit = 4;

plNetworkSession* pSession = pWorld->GetOrCreateModule<plNetworkWorldModule>()->GetSession();
pSession->CreateSession(config);
// The lobby is created asynchronously. Once pSession->GetLobbyId().IsValid(), the lobby carries the
// attributes "session_address" (this host's user id, or host:port on ENet) and "session_driver".
```

Join by lobby id:

```cpp
plNetworkConfig config;
config.m_sLobbyId = "<lobby id from Find, an invite or a friend>";

pSession->JoinSession(config);
// pSession->IsJoiningLobby() is true and GetSessionState() reports Lobby while the platform join is
// pending. The address and driver are read from the lobby; StartClient runs on the next world update.
```

`LeaveSession()` also leaves the platform lobby the session created or joined. From scripts the same
fields are exposed as `Networking.SetLobbyId`, `GetLobbyId`, `SetCreatePlatformLobby`,
`SetDriverType("ENet"|"Platform"|<registered name>)` and `IsJoiningLobby`.

## Scripts

AngelScript, C# and Visual Script share the functions of the `Networking` class. AngelScript calls them
with the prefix `plNetworking::`. A script receives the messages below when its object has a network
component, for example a `NetworkedEventComponent`.

| Function | Where | What it does |
| --- | --- | --- |
| `SendToServer(Name, Value)` | client, host | Sends a named value to the server. |
| `SendToClient(ClientID, Name, Value)`, `SendToAllClients(Name, Value)` | server, host | Sends to one client, or to all of them and the host's own player. |
| `SetReady(Ready)` | client, host | Sets the local player's ready state and tells the server. |
| `IsPlayerReady(ClientID)`, `AreAllPlayersReady()` | server, host | What the players set. A client only knows its own state. |
| `RegisterNetworkPrefab(Prefab)` | everywhere | Allows a prefab to be spawned. Every peer registers the same prefabs under the same names. |
| `SpawnNetworkObject(Prefab, Transform, OwnerClientID)`, `DespawnNetworkObject(NetworkID)` | server, host | Creates and removes an object on every peer. |
| `GetOwnerClientID(Object)` | everywhere | The player a spawned object belongs to. |
| `GetLastDisconnectReason()` | everywhere | Why the last session ended. |
| `SetScriptMessageLimit(MaxPerSecond)` | server, host | How many messages one client may send per second, 120 by default. |

```angelscript
class Lobby : plAngelScriptClass
{
    void OnMsgNetworkScriptMessage(plMsgNetworkScriptMessage@ msg)
    {
        plString sName;
        if (plNetworking::IsHost() && msg.Name == "PlayerName" && msg.TryGetString(sName))
            plLog::Info("Player {} is called {}", msg.SenderClientID, sName);
    }

    void OnMsgNetworkPlayerLeft(plMsgNetworkPlayerLeft@ msg)
    {
        plLog::Info("Player {} left", msg.ClientID);
    }
}
```

- A message is a name of up to 64 bytes and one value: a bool, a number, a `plVec3` or a text of up to
  1024 bytes. Messages arrive reliably and in order. The send functions return false when nothing is sent.
- `SenderClientID` comes from the connection, so a client can't pretend to be another one. The server
  still has to check the value itself: a modified game can send any name and any value.
- The server drops what a client sends beyond the limit, and disconnects a client that keeps sending
  malformed messages.
- `plMsgNetworkPlayerJoined`, `plMsgNetworkPlayerLeft` and `plMsgNetworkAllPlayersReady` are sent on
  the server and host only. A host that wants its clients to know the players tells them.
- The reasons are `ClientQuit`, `ServerShutdown`, `Kicked`, `RateLimited`, `Timeout` (also when no server
  answered), `VersionMismatch` and `ServerFull`.

Messages and ready states need this version of the package on both sides. An older peer drops them; the
protocol version did not change.

## Network drivers

A peer runs on one driver, picked by name from `plNetworkDriverRegistry`. `ENet` and `Platform` are
built in; any plugin can add its own, so a driver can ship as its own package or live in a game's
plugin. The peer takes the first of:

1. The `Networking.Driver` CVar, when it is set. It applies to every new peer and can be given on the
   command line: `-Networking.Driver MyDriver`.
2. `plNetworkConfig::m_sDriver` (the `Driver` property).
3. `plNetworkConfig::m_DriverType`.

A name that isn't registered falls back to ENet with a warning. After the peer starts, its
`m_Config.m_sDriver` holds the driver it runs on.

A driver implements `plNetworkDriverInterface` and is registered when its plugin starts:

```cpp
#include <NetworkPlugin/Core/Driver/DriverRegistry.h>

class MyDriver : public plNetworkDriverInterface
{
  plStringView GetDriverName() const override { return "MyDriver"; }
  // Initalize, Listen, Connect, PopEvent, SendMessages, ...

  // Optional: what a platform lobby advertises as this host's address. Clients get it as
  // m_sServerAddress, with this driver selected. Empty advertises "<address>:<port>".
  plString GetLocalSessionAddress() const override;
};

ON_CORESYSTEMS_STARTUP { plNetworkDriverRegistry::RegisterDriver<MyDriver>("MyDriver").IgnoreResult(); }
ON_CORESYSTEMS_SHUTDOWN { plNetworkDriverRegistry::UnregisterDriver("MyDriver"); }
```

A driver package depends on `plasma.networking` and links `plNetworkPlugin`. Names are compared
without case and can't be taken twice. Stop every peer on a driver before its plugin unloads.
Network condition simulation (`net_sim_*`) wraps every driver, custom ones included.

## Building

Requires an engine SDK — a built engine checkout — named by `PLASMA_SDK_ROOT`:

```bash
PLASMA_SDK_ROOT=/path/to/engine plasmabuild build EditorPluginNetworking
```

Output lands in `Bin/Windows_x64_Development/`.

## Publishing a new version

Staging and publishing are driven from the engine and registry repositories:

```bash
# engine repo - stage and validate, emitting machine-readable output
python Utilities/PackageInspector.py <staged-package-dir> --json <out>.json

# registry repo - upload blobs and record the release
python tools/publish_package.py <out>.json
```

Versions are immutable. A mistake is fixed by publishing a new patch version, never by replacing an
existing one — every lock file that already trusts a version must keep resolving to the same bytes.
