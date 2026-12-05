#pragma once

#include <EditorFramework/Assets/AssetDocumentManager.h>
#include <EditorFramework/Assets/SimpleAssetDocument.h>
#include <GuiFoundation/DocumentWindow/DocumentWindow.h>
#include <NetworkPlugin/Core/PlayScenario.h>

/// \brief A Play Scenario (.plPlayScenario): the server and clients the editor starts together to play a scene.
///
/// The output is the scenario's properties in binary; only the editor reads it (plPlayScenarioRunner).
class plPlayScenarioAssetDocument : public plSimpleAssetDocument<plPlayScenarioDesc>
{
  PL_ADD_DYNAMIC_REFLECTION(plPlayScenarioAssetDocument, plSimpleAssetDocument<plPlayScenarioDesc>);

public:
  plPlayScenarioAssetDocument(plStringView sDocumentPath);

protected:
  virtual void InitializeAfterLoading(bool bFirstTimeCreation) override;

  virtual plTransformStatus InternalTransformAsset(plStreamWriter& stream, plStringView sOutputTag, const plPlatformProfile* pAssetProfile,
    const plAssetFileHeader& assetHeader, plBitflags<plTransformFlags> transformFlags) override;
};

class plPlayScenarioAssetDocumentManager : public plAssetDocumentManager
{
  PL_ADD_DYNAMIC_REFLECTION(plPlayScenarioAssetDocumentManager, plAssetDocumentManager);

public:
  plPlayScenarioAssetDocumentManager();
  ~plPlayScenarioAssetDocumentManager();

  static constexpr const char* DocumentTypeName = "PlayScenario";

  OutputReliability GetAssetTypeOutputReliability() const override { return OutputReliability::Perfect; }

  /// \brief Reads a scenario asset's output (transforming it first when it is out of date).
  static plResult LoadScenario(const plUuid& assetGuid, plPlayScenarioDesc& out_desc);

private:
  void OnDocumentManagerEvent(const plDocumentManager::Event& e);
  void InternalCreateDocument(plStringView sDocumentTypeName, plStringView sPath, bool bCreateNewDocument, plDocument*& out_pDocument,
    const plDocumentObject* pOpenContext) override;
  void InternalGetSupportedDocumentTypes(plDynamicArray<const plDocumentTypeDescriptor*>& inout_documentTypes) const override;
  bool GeneratesProfileSpecificAssets() const override { return false; }

  plAssetDocumentTypeDescriptor m_DocTypeDesc;
};

/// The scenario's window: its properties.
class plPlayScenarioAssetDocumentWindow : public plDocumentWindow
{
public:
  plPlayScenarioAssetDocumentWindow(plDocument* pDocument);
};
