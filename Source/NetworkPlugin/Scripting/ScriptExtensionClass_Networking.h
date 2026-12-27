#pragma once

#include <NetworkPlugin/NetworkPluginDLL.h>
#include <NetworkPlugin/Core/NetworkTypes.h>

class plGameObject;
class plWorld;

class PL_NETWORKPLUGIN_DLL plScriptExtensionClass_Networking
{
public:
  static void SetServerAddress(plWorld* pWorld, plStringView sAddress);
  static plString GetServerAddress(plWorld* pWorld);

  static void SetServerPort(plWorld* pWorld, plUInt32 uiPort);
  static plUInt16 GetServerPort(plWorld* pWorld);

  static void SetConnectionLimit(plWorld* pWorld, plUInt32 uiConnectionLimit);
  static plUInt16 GetConnectionLimit(plWorld* pWorld);

  static void SetMessageSize(plWorld* pWorld, plUInt32 uiMessageSize);
  static plUInt16 GetMessageSize(plWorld* pWorld);

  static void SetMessagePoolSize(plWorld* pWorld, plUInt32 uiMessagePoolSize);
  static plUInt16 GetMessagePoolSize(plWorld* pWorld);

  static void SetTickRate(plWorld* pWorld, float fTickRate);
  static float GetTickRate(plWorld* pWorld);

  static void SetGameVersion(plWorld* pWorld, plUInt32 uiGameVersion);

  static bool StartServer(plWorld* pWorld);
  static bool StartClient(plWorld* pWorld);
  static bool StartHost(plWorld* pWorld);
  static void Stop(plWorld* pWorld);
  static void KickClient(plWorld* pWorld, plUInt32 uiClientID);

  static bool IsClient(plWorld* pWorld);
  static bool IsServer(plWorld* pWorld);
  static bool IsHost(plWorld* pWorld);
  static bool IsConnected(plWorld* pWorld);
  static bool IsOffline(plWorld* pWorld);

  static plEnum<plNetworkRoleEnum> GetRole(plWorld* pWorld);
  static plEnum<plNetworkConnectionState> GetStatus(plWorld* pWorld);
  static plUInt32 GetLocalClientID(plWorld* pWorld);
  static plUInt32 GetServerClientID(plWorld* pWorld);

  static double GetSyncedTimeSeconds(plWorld* pWorld);
  static double GetRTTSeconds(plWorld* pWorld);

  static void SetRateLimit(plWorld* pWorld, plUInt32 uiMaxMessagesPerSecond);
  static plUInt32 GetRateLimit(plWorld* pWorld);
  static void SetMaxRateLimitViolations(plWorld* pWorld, plUInt32 uiMaxViolations);

  /// Platform lobby to join through plNetworkSession::JoinSession.
  static void SetLobbyId(plWorld* pWorld, plStringView sLobbyId);

  /// The session's active lobby id, else the configured one.
  static plString GetLobbyId(plWorld* pWorld);

  static void SetCreatePlatformLobby(plWorld* pWorld, bool bCreate);
  static bool IsJoiningLobby(plWorld* pWorld);

  /// "ENet", "Platform" or the name of a driver a plugin registered (plNetworkDriverRegistry).
  static void SetDriverType(plWorld* pWorld, plStringView sDriverType);

  /// Sends a named value (bool, number, plVec3 or text) to the server. It arrives as plMsgNetworkScriptMessage on every
  /// object with a network component. A host's own messages arrive in its next network update. False when nothing is sent.
  static bool SendToServer(plWorld* pWorld, plStringView sName, const plVariant& value);

  /// Server and host only: like SendToServer, for one client or for all clients. All includes the player of a host.
  static bool SendToClient(plWorld* pWorld, plUInt32 uiClientID, plStringView sName, const plVariant& value);
  static bool SendToAllClients(plWorld* pWorld, plStringView sName, const plVariant& value);

  /// Script messages and ready changes the server takes from one client per second (0 = no limit). It drops the rest.
  static void SetScriptMessageLimit(plWorld* pWorld, plUInt32 uiMaxPerSecond);

  /// Sets whether the local player is ready and tells the server. False without a connection and on a dedicated server.
  static bool SetReady(plWorld* pWorld, bool bReady);

  /// The server knows the state of every player, a client only its own.
  static bool IsPlayerReady(plWorld* pWorld, plUInt32 uiClientID);

  /// Server and host only: true when there are players and all of them are ready.
  static bool AreAllPlayersReady(plWorld* pWorld);

  /// Why the last session ended. Timeout also when no server answered, Unknown when the connection closed without a reason.
  static plEnum<plNetworkDisconnectReason> GetLastDisconnectReason(plWorld* pWorld);

  /// Allows a prefab for SpawnNetworkObject. Every peer registers the same prefabs under the same names.
  static void RegisterNetworkPrefab(plWorld* pWorld, plStringView sPrefab);

  /// Server and host only: spawns a registered prefab for everyone, owned by a player or by the server. Returns the
  /// network ID of the object, 0 on failure.
  static plUInt32 SpawnNetworkObject(plWorld* pWorld, plStringView sPrefab, const plTransform& transform, plUInt32 uiOwnerClientID);

  /// Server and host only: removes an object that SpawnNetworkObject created from every peer.
  static bool DespawnNetworkObject(plWorld* pWorld, plUInt32 uiNetworkID);

  /// The client that owns the spawned object pObject belongs to; the server when nobody does.
  static plUInt32 GetOwnerClientID(plWorld* pWorld, plGameObject* pObject);
};

PL_DECLARE_REFLECTABLE_TYPE(PL_NETWORKPLUGIN_DLL, plScriptExtensionClass_Networking);