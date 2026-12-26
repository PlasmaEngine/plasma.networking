#pragma once

#include <NetworkPlugin/NetworkPluginDLL.h>
#include <NetworkPlugin/Core/NetworkTypes.h>
#include <NetworkPlugin/Core/NetworkClient.h>
#include <NetworkPlugin/Core/NetworkMessage.h>
#include <NetworkPlugin/Core/NetworkMessages.h>

#include <Foundation/Containers/HashTable.h>
#include <Foundation/Types/RefCounted.h>
#include <Foundation/Types/SharedPtr.h>
#include <GameEngine/PlatformServices/PlatformOperation.h>

class plNetworkWorldModule;

/// @brief Session lifecycle states
struct plNetworkSessionState
{
  using StorageType = plUInt8;

  enum Enum : plUInt8
  {
    None = 0,       ///< No session active
    Lobby,          ///< In lobby, waiting for players
    Loading,        ///< Level is loading
    InGame,         ///< Gameplay is active
    PostGame,       ///< Post-game screen (scoreboards, etc.)
    Migrating,      ///< Host migration in progress (reserved for future)
    Default = None
  };
};

/// @brief High-level session management for multiplayer games.
///
/// Wraps the lower-level NetworkWorldModule connection APIs and adds
/// session concepts: lobby state, ready checks, player tracking,
/// and lifecycle callbacks.
///
/// On the **host/server** the session is authoritative: only the session leader
/// (the host) can call StartGame(). Ready state is tracked in memory on the host.
///
/// On **clients** the session mirrors state received from the host via the
/// OnSessionStateChanged callback.
class PL_NETWORKPLUGIN_DLL plNetworkSession
{
public:
  plNetworkSession();
  ~plNetworkSession();

  /// @brief Initialize with the network world module
  void Initialize(plNetworkWorldModule* pNetworkModule);

  /// @brief Shutdown and reset all state
  void Shutdown();

  //////////////////////////////////////////////////////////////////////////
  // Session Lifecycle
  //////////////////////////////////////////////////////////////////////////

  /// @brief Create a new session as host
  /// @param config Network configuration (port, limits, etc.)
  /// @return True if the session was created successfully
  ///
  /// With m_bCreatePlatformLobby a platform lobby is created afterwards; once it exists its
  /// "session_address" / "session_driver" attributes point at this host and GetLobbyId() is valid.
  bool CreateSession(const plNetworkConfig& config);

  /// @brief Join an existing session as a client
  /// @param config Network configuration (server address, port, etc.)
  /// @return True if the connection attempt started
  ///
  /// With m_sLobbyId set the platform lobby is joined first; the address comes from its attributes
  /// and the client starts on the next world update. IsJoiningLobby() is true meanwhile.
  bool JoinSession(const plNetworkConfig& config);

  /// @brief Leave the current session, and the platform lobby it created or joined
  void LeaveSession();

  /// @brief Runs a client start that a resolved lobby join deferred; called by the world module every update
  void Update();

  /// @brief The platform lobby this session created or joined; invalid otherwise
  PL_NODISCARD plPlatformLobbyId GetLobbyId() const { return m_LobbyId; }

  /// @brief True from JoinSession with a lobby id until the client connection is started
  PL_NODISCARD bool IsJoiningLobby() const { return m_bJoiningLobby; }

  //////////////////////////////////////////////////////////////////////////
  // Session Properties
  //////////////////////////////////////////////////////////////////////////

  /// @brief Set the maximum number of players for this session
  void SetMaxPlayers(plUInt32 uiMaxPlayers) { m_uiMaxPlayers = uiMaxPlayers; }

  /// @brief Get the maximum number of players
  PL_NODISCARD plUInt32 GetMaxPlayers() const { return m_uiMaxPlayers; }

  /// @brief Set session visibility (for future matchmaking integration)
  void SetSessionVisibility(bool bPublic) { m_bPublicSession = bPublic; }

  /// @brief Get session visibility
  PL_NODISCARD bool IsPublicSession() const { return m_bPublicSession; }

  /// @brief Get the current session state
  PL_NODISCARD plNetworkSessionState::Enum GetSessionState() const { return m_State; }

  /// @brief Set the session state (typically called by the host)
  void SetSessionState(plNetworkSessionState::Enum state);

  /// @brief Get a list of connected player client IDs
  PL_NODISCARD const plDynamicArray<plUInt32>& GetPlayerList() const { return m_PlayerList; }

  /// @brief Get the number of connected players
  PL_NODISCARD plUInt32 GetPlayerCount() const { return m_PlayerList.GetCount(); }

  //////////////////////////////////////////////////////////////////////////
  // Ready State
  //////////////////////////////////////////////////////////////////////////

  /// @brief Set the ready state for a player (host tracks this)
  /// On a connected client, setting the local player's state also sends it to the server.
  void SetReady(plUInt32 uiClientID, bool bReady);

  /// @brief Convenience: set the local player's ready state
  void SetLocalReady(bool bReady);

  /// @brief Check if a specific player is ready
  PL_NODISCARD bool IsPlayerReady(plUInt32 uiClientID) const;

  /// @brief Check if all connected players are ready
  PL_NODISCARD bool AreAllPlayersReady() const;

  /// @brief Check if the local player is the session leader (host)
  PL_NODISCARD bool IsSessionLeader() const;

  //////////////////////////////////////////////////////////////////////////
  // Game Flow
  //////////////////////////////////////////////////////////////////////////

  /// @brief Start the game (leader only).
  /// Transitions from Lobby to Loading.
  /// If a LevelManager is available and sLevelPath is provided, triggers level load.
  /// @param sLevelPath Optional level to load. Empty = just transition state.
  /// @return True if state transition was valid (was in Lobby).
  bool StartGame(const plString& sLevelPath = plString());

  //////////////////////////////////////////////////////////////////////////
  // Script Messages
  //////////////////////////////////////////////////////////////////////////

  /// Longest name of a script message, in bytes.
  static constexpr plUInt32 MaxScriptMessageNameLength = 64;

  /// Longest text a script message carries as its value, in bytes.
  static constexpr plUInt32 MaxScriptMessageTextLength = 1024;

  /// @brief Sends a named value to the server, reliably and in order.
  ///
  /// The receiver gets it as plMsgNetworkScriptMessage on every object with a network component. The value is a bool, a
  /// number, a plVec3 or a text. Returns false and sends nothing without a connection or with an invalid name or value.
  /// What a host sends to itself is delivered in its next network update.
  bool SendScriptMessageToServer(plStringView sName, const plVariant& value);

  /// @brief Server only: sends a named value to one client, see SendScriptMessageToServer.
  bool SendScriptMessageToClient(plUInt32 uiClientID, plStringView sName, const plVariant& value);

  /// @brief Server only: sends a named value to every client and to a host itself, see SendScriptMessageToServer.
  bool SendScriptMessageToAllClients(plStringView sName, const plVariant& value);

  /// @brief Script messages and ready changes the server takes from one client per second (0 = no limit). It drops the rest.
  void SetScriptMessageLimit(plUInt32 uiMaxPerSecond) { m_uiScriptMessageLimit = uiMaxPerSecond; }
  PL_NODISCARD plUInt32 GetScriptMessageLimit() const { return m_uiScriptMessageLimit; }

  //////////////////////////////////////////////////////////////////////////
  // Internal - called by NetworkWorldModule
  //////////////////////////////////////////////////////////////////////////

  /// @brief Handles an RPC frame addressed to the session itself. The sender's ID comes from its connection.
  void HandleSessionCall(plNetworkMessage& msg, plUInt32 uiCallID, plUInt32 uiSenderClientID);

  /// @brief Delivers the script messages this peer sent to itself
  void DeliverLocalScriptMessages();

  /// @brief Forgets the ready states and undelivered messages of the session that ended
  void OnSessionEnded();

  /// @brief Notify session that a client connected
  void OnClientConnected(plUInt32 uiClientID);

  /// @brief Notify session that a client disconnected
  void OnClientDisconnected(plUInt32 uiClientID);

private:
  /// Shared with pending lobby completions so a completion for a session that shut down is dropped.
  struct Liveness : public plRefCounted
  {
    bool m_bAlive = true;
  };

  bool JoinViaLobby(const plNetworkConfig& config);
  void CreatePlatformLobby(const plNetworkConfig& config);
  void OnLobbyCreated(const plPlatformOperation& op);
  void OnLobbyJoined(const plPlatformOperation& op);
  void LeavePlatformLobby();
  plString BuildLocalSessionAddress() const;
  plSharedPtr<Liveness> GetLiveness();

  /// @brief An RPC frame for the session, with the arguments in the RPC format
  plNetworkMessage MakeSessionCall(plUInt32 uiCallID, plArrayPtr<const plVariant> arguments) const;

  /// @brief Server side: counts a call of this client; false when it is over the limit
  bool CountSessionCall(plUInt32 uiClientID);

  void QueueLocalScriptMessage(plStringView sName, const plVariant& value);

  plNetworkWorldModule* m_pNetworkModule = nullptr;

  plNetworkSessionState::Enum m_State = plNetworkSessionState::None;
  plUInt32 m_uiMaxPlayers = 16;
  bool m_bPublicSession = false;

  /// @brief List of connected player client IDs
  plDynamicArray<plUInt32> m_PlayerList;

  /// @brief Ready state per client ID (host-authoritative)
  plHashTable<plUInt32, bool> m_ReadyStates;

  /// @brief Platform lobby this session created or joined
  plPlatformLobbyId m_LobbyId;
  bool m_bInPlatformLobby = false;

  /// @brief Lobby join in progress; m_PendingConfig starts the client on the next Update()
  bool m_bJoiningLobby = false;
  bool m_bPendingClientStart = false;
  plNetworkConfig m_PendingConfig;

  /// @brief Id of the outstanding lobby Create/Join; stale completions are ignored
  plUInt64 m_uiLobbyOperationId = 0;
  plSharedPtr<Liveness> m_pLiveness;

  plUInt32 m_uiScriptMessageLimit = 120;

  /// @brief Script messages this peer sent to itself, delivered in the next network update
  plDynamicArray<plMsgNetworkScriptMessage> m_LocalScriptMessages;
};
