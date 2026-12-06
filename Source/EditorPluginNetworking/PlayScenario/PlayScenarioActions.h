#pragma once

#include <GuiFoundation/Action/BaseActions.h>

class plPlayScenarioRunner;

/// \brief "Play Scenario" in the scene toolbar, next to Play: the button starts the current scenario, or stops the one
/// that runs; its menu picks a scenario (built-in templates and the project's Play Scenario assets), stops every
/// instance and opens the instance strip.
class plPlayScenarioActions
{
public:
  static void RegisterActions();
  static void UnregisterActions();

  /// Maps the action into the scene plugin's toolbars and Scene menus; logs when the scene plugin's maps are missing.
  static void MapActions();

  static plActionDescriptorHandle s_hPlayScenario;
};

/// The button and its menu. Execute() also takes a value from scripts and MCP: a scenario key (see
/// plPlayScenarioRunner::GetChoices) starts that scenario, "stop" ends the session and "panel" opens the instance strip.
class plPlayScenarioAction : public plDynamicActionAndMenuAction
{
  PL_ADD_DYNAMIC_REFLECTION(plPlayScenarioAction, plDynamicActionAndMenuAction);

public:
  plPlayScenarioAction(const plActionContext& context, const char* szName, const char* szIconPath);
  ~plPlayScenarioAction();

  virtual void GetEntries(plDynamicArray<plDynamicMenuAction::Item>& out_entries) override;
  virtual void Execute(const plVariant& value) override;

private:
  void RunnerChanged(const plPlayScenarioRunner& runner);
  void UpdateState();
};
