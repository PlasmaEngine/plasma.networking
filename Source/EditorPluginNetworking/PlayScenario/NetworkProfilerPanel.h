#pragma once

#include <EditorUi/Content.h>
#include <GameUiPlugin/Elements/UiDrawList.h>
#include <GameUiPlugin/Resources/UiDocumentResource.h>

/// \brief The network profiler of a running Play Scenario ("Panel.NetworkProfiler").
///
/// The instances are listed on the left. For the selected one it draws what it sent and received per second over the last
/// minute, the transport's overhead, the updates the bandwidth budget held back, and the top senders and receivers of the
/// last five seconds by category, component or RPC, and object. The buttons change the instance's simulated conditions,
/// add a lag spike, or disconnect a client, through the instance's admin console. The numbers come from the instance's
/// status file, which its network profiler fills every two seconds; when the session ends each instance writes its last
/// minute to a .plNetCapture file with a JSON summary.
class plNetworkProfilerPanel : public plEditorUiContent
{
public:
  plNetworkProfilerPanel();

  static constexpr const char* PanelId = "Panel.NetworkProfiler";

  static void Register();
  static void Unregister();

protected:
  virtual void OnUiUpdate() override;
  virtual void OnUiEvent(const plMsgUiEvent& event) override;

private:
  void BuildDocument();
  plUiDocumentResourceHandle BuildRowTemplate();
  void Refresh();
  void Draw();
  void RunCommand(plStringView sCommand);

  bool m_bBuilt = false;
  plUInt32 m_uiSeenVersion = 0;
  plUInt32 m_uiSelected = 0;
  plVec2 m_vDrawnSize = plVec2::MakeZero();
  plString m_sLastReply;
  plUiDrawListWriter m_Writer;
};
