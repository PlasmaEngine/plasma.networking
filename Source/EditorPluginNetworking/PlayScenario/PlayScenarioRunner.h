#pragma once

#include <EditorUi/Content.h>
#include <EditorUi/Runtime.h>
#include <Foundation/Communication/Event.h>
#include <Foundation/Configuration/Singleton.h>
#include <Foundation/System/ProcessGroup.h>
#include <Foundation/Threading/Mutex.h>
#include <Foundation/Types/UniquePtr.h>
#include <GameUiPlugin/Resources/UiDocumentResource.h>
#include <NetworkPlugin/Core/PlayScenario.h>

class plDocument;

/// \brief Plays the open scene with a Play Scenario: a server and clients in separate processes.
///
/// Start() exports the scene once, then starts the server (PlasmaServer or a listen-server Player) and waits until its
/// status file says it listens before it starts the clients. An engine without PlasmaServer runs the dedicated server in
/// a headless Player. Windowed instances are tiled over the scenario's monitor.
/// All processes belong to one process group, so none outlives the editor, even when it crashes. Every instance writes a
/// status file (-statusfile) that the instance strip shows (state, players, ping), and its console output goes to the
/// editor's log with the instance's name in front. An instance that exits on its own is reported, the others keep
/// running; StopAll() ends the session.
class plPlayScenarioRunner
{
  PL_DECLARE_SINGLETON(plPlayScenarioRunner);

public:
  plPlayScenarioRunner();
  ~plPlayScenarioRunner();

  /// Built-in modes ("builtin:solo", "builtin:listen", "builtin:dedicated"), which take their clients from
  /// GetClientCount(), and the project's Play Scenario assets (their GUID as text).
  struct Choice
  {
    plString m_sKey;
    plString m_sTitle;
  };

  static void GetChoices(plDynamicArray<Choice>& out_choices);

  /// \brief Starts the scenario for the scene document; a running session is stopped first.
  plResult Start(plStringView sScenarioKey, plDocument* pSceneDocument);

  void StopAll();
  void StopInstance(plUInt32 uiInstance);

  bool IsRunning() const;

  /// The scenario the toolbar button starts: the last one started, or the dedicated server template.
  plStringView GetCurrentScenario() const { return m_sCurrentScenario; }
  void SetCurrentScenario(plStringView sKey);
  plString GetCurrentScenarioTitle() const;

  /// \brief The windowed clients the built-in modes start, chosen apart from the mode: 1 up to the window limit. Solo
  /// starts none, and a listen server's own window counts towards the limit.
  void SetClientCount(plUInt32 uiClients);
  plUInt32 GetChosenClientCount() const { return m_uiClients; }

  /// \brief The clients the built-in mode sKey starts; 0 for a scenario asset.
  plUInt32 GetClientCount(plStringView sKey) const;

  /// \brief The most clients the built-in mode sKey can start; 0 for Solo and for a scenario asset.
  static plUInt32 GetMaxClients(plStringView sKey);

  enum class State : plUInt8
  {
    Waiting,  ///< a client waiting for the server to listen
    Starting, ///< launched, no status yet
    Running,
    Exited,   ///< ended on its own with exit code 0
    Crashed,  ///< ended on its own with another exit code
    Stopped,  ///< ended by Stop
    Failed,   ///< could not be launched
  };

  struct Instance
  {
    plPlayScenarioLaunch m_Launch;
    State m_State = State::Waiting;
    plInt32 m_iProcess = -1; ///< index into the process group
    plInt32 m_iExitCode = 0;
    plTime m_Launched;

    // from the status file
    plString m_sGameState; ///< starting, loading, running, stopping
    plInt32 m_iPlayers = -1;
    plInt32 m_iMaxPlayers = -1;
    bool m_bConnected = false;
    bool m_bListening = false;
    double m_fRttMs = 0.0;

    // the network profiler's part of the status file ("netProfile")
    struct Traffic
    {
      plString m_sCategory;
      plString m_sName;
      plString m_sObject;
      double m_fBytesPerSecond = 0.0;
    };

    plDynamicArray<plUInt32> m_SentBytesPerSecond;     ///< the last minute, oldest first
    plDynamicArray<plUInt32> m_ReceivedBytesPerSecond;
    plHybridArray<Traffic, 5> m_TopSent;               ///< over the last five seconds
    plHybridArray<Traffic, 5> m_TopReceived;
    double m_fOverheadShare = 0.0;                     ///< the transport's share of what went over the wire
    plUInt32 m_uiBudgetSkips = 0;
    plUInt32 m_uiPacketsLost = 0;

    plUInt16 m_uiAdminPort = 0;  ///< the instance's admin console (127.0.0.1, token protected)
    plString m_sCaptureFile;     ///< written when the instance's session ends (-net.profile)
    plUInt64 m_uiStatusHash = 0; ///< of the status file last read
  };

  const plDynamicArray<Instance>& GetInstances() const { return m_Instances; }

  /// Changes whenever an instance's state or status changes, for the panel.
  plUInt32 GetVersion() const { return m_uiVersion; }

  /// Fires on the main thread after a start, a stop, a status change or a new current scenario.
  plEvent<const plPlayScenarioRunner&> m_ChangedEvent;

  /// \brief Runs an admin command on a running instance ("net.sim mobile4g", "net.spike 500 2", "net.disconnect") over
  /// its admin console, and returns the reply's lines. Blocks for at most a second.
  plResult SendCommand(plUInt32 uiInstance, plStringView sCommand, plStringBuilder& out_sReply);

  /// \brief SendCommand's connection on its own: any thread may run it, with the port and token it was given.
  static plResult RunAdminCommand(plUInt16 uiPort, plStringView sToken, plStringView sCommand, plStringBuilder& out_sReply);

  /// The session's admin token; empty when it could not be written.
  const plString& GetAdminToken() const { return m_sAdminToken; }

  /// Where the session's status files, window configurations and captures go.
  const plString& GetStatusDirectory() const { return m_sStatusDirectory; }

  static plStringView GetStateName(State state);

  /// \brief "Dedicated server", "Listen server", "Client" or "Headless client".
  static plStringView GetRoleName(plPlayScenarioRole::Enum role);

private:
  void Broadcast();
  void Tick();
  void Launch(Instance& ref_instance);

  /// \brief The absolute path of an engine program ("Player", "PlasmaServer"); empty when this engine does not have it.
  static plString FindProgram(plStringView sName);

  /// \brief Fails, with the reason in plain words, when a program the scenario needs is missing. out_bServerInPlayer: the
  /// engine has no PlasmaServer, so the Player runs the dedicated server.
  static plResult CheckPrograms(const plPlayScenarioDesc& desc, bool& out_bServerInPlayer, plStringBuilder& out_sProblem);

  /// Clients that still wait for the server are not started any more.
  void GiveUpWaitingClients();

  void ReadStatus(Instance& ref_instance);
  void FlushLog();
  plResult WriteWindowConfig(const Instance& instance, plUInt32 uiWindowCount, plStringBuilder& out_sFile) const;
  plResult ResolveScenario(plStringView sKey, plPlayScenarioDesc& out_desc) const;

  plUniquePtr<plProcessGroup> m_pGroup;
  plDynamicArray<Instance> m_Instances;
  plPlayScenarioDesc m_Desc;
  plString m_sStatusDirectory;
  plString m_sAdminToken;
  plString m_sAdminTokenFile;
  plString m_sCurrentScenario = "builtin:dedicated";
  plUInt32 m_uiClients = 2;
  plTime m_ServerLaunched;
  bool m_bClientsReleased = false;
  plUInt32 m_uiVersion = 1;
  plUInt32 m_uiBroadcastVersion = 0;

  plEditorUiTimerGroup m_Timers;
  plUInt32 m_uiTickTimer = 0;

  plMutex m_LogMutex;
  plDynamicArray<plString> m_PendingLog; ///< console lines from the instances' output threads
};

/// \brief The instance strip: one row per instance of the running scenario with its state, players and ping, and a stop
/// button; "Stop all" ends the session. An application panel of the engine shell ("Panel.PlayScenario").
class plPlayScenarioPanel : public plEditorUiContent
{
public:
  plPlayScenarioPanel();

  static constexpr const char* PanelId = "Panel.PlayScenario";

  static void Register();
  static void Unregister();

protected:
  virtual void OnUiUpdate() override;
  virtual void OnUiEvent(const plMsgUiEvent& event) override;

private:
  void BuildDocument();
  plUiDocumentResourceHandle BuildRowTemplate();
  void Refresh();

  bool m_bBuilt = false;
  plUInt32 m_uiSeenVersion = 0;
};
