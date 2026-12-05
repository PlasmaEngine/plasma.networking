#include <EditorPluginNetworking/EditorPluginNetworkingPCH.h>

#include <EditorFramework/Assets/AssetCurator.h>
#include <EditorPluginNetworking/PlayScenario/PlayScenarioAsset.h>
#include <Foundation/IO/FileSystem/FileReader.h>
#include <Foundation/IO/MemoryStream.h>
#include <Foundation/Serialization/ReflectionSerializer.h>
#include <Foundation/Utilities/AssetFileHeader.h>
#include <ToolsFoundation/Object/DocumentObjectManager.h>

// clang-format off
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plPlayScenarioAssetDocument, 1, plRTTINoAllocator)
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plPlayScenarioAssetDocumentManager, 1, plRTTIDefaultAllocator<plPlayScenarioAssetDocumentManager>)
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

namespace
{
  // the output starts with this, so an output written by a later layout is recognised
  constexpr plUInt8 s_uiOutputVersion = 1;
} // namespace

plPlayScenarioAssetDocument::plPlayScenarioAssetDocument(plStringView sDocumentPath)
  : plSimpleAssetDocument<plPlayScenarioDesc>(sDocumentPath, plAssetDocEngineConnection::None)
{
}

void plPlayScenarioAssetDocument::InitializeAfterLoading(bool bFirstTimeCreation)
{
  SUPER::InitializeAfterLoading(bFirstTimeCreation);

  if (!bFirstTimeCreation)
    return;

  // a new scenario starts as a dedicated server with two clients, the case it exists for
  plPlayScenarioDesc::MakeTemplate(plPlayScenarioDesc::Template::DedicatedServerAndClients, *GetProperties());
  ApplyNativePropertyChangesToObjectManager(true);
}

plTransformStatus plPlayScenarioAssetDocument::InternalTransformAsset(plStreamWriter& stream, plStringView sOutputTag, const plPlatformProfile* pAssetProfile,
  const plAssetFileHeader& assetHeader, plBitflags<plTransformFlags> transformFlags)
{
  PL_IGNORE_UNUSED(sOutputTag);
  PL_IGNORE_UNUSED(pAssetProfile);
  PL_IGNORE_UNUSED(assetHeader);
  PL_IGNORE_UNUSED(transformFlags);

  plStringBuilder sProblem;
  if (GetProperties()->Validate(sProblem).Failed())
    return plTransformStatus(plFmt("The scenario cannot run: {}", sProblem));

  stream << s_uiOutputVersion;
  plReflectionSerializer::WriteObjectToBinary(stream, plGetStaticRTTI<plPlayScenarioDesc>(), GetProperties());
  return plTransformStatus(PL_SUCCESS);
}

//////////////////////////////////////////////////////////////////////////

plPlayScenarioAssetDocumentManager::plPlayScenarioAssetDocumentManager()
{
  plDocumentManager::s_Events.AddEventHandler(plMakeDelegate(&plPlayScenarioAssetDocumentManager::OnDocumentManagerEvent, this));

  m_DocTypeDesc.m_sDocumentTypeName = DocumentTypeName;
  m_DocTypeDesc.m_sFileExtension = "plPlayScenario";
  m_DocTypeDesc.m_sIcon = ":/AssetIcons/PlayScenario.svg";
  m_DocTypeDesc.m_sAssetCategory = "Networking";
  m_DocTypeDesc.m_pDocumentType = plGetStaticRTTI<plPlayScenarioAssetDocument>();
  m_DocTypeDesc.m_pManager = this;
  m_DocTypeDesc.m_CompatibleTypes.PushBack("CompatibleAsset_PlayScenario");
  m_DocTypeDesc.m_sResourceFileExtension = "plPlayScenarioBin";
  m_DocTypeDesc.m_AssetDocumentFlags = plAssetDocumentFlags::AutoTransformOnSave;
}

plPlayScenarioAssetDocumentManager::~plPlayScenarioAssetDocumentManager()
{
  plDocumentManager::s_Events.RemoveEventHandler(plMakeDelegate(&plPlayScenarioAssetDocumentManager::OnDocumentManagerEvent, this));
}

plResult plPlayScenarioAssetDocumentManager::LoadScenario(const plUuid& assetGuid, plPlayScenarioDesc& out_desc)
{
  plAssetCurator* pCurator = plAssetCurator::GetSingleton();

  plString sDocumentPath;
  plString sOutput;
  {
    auto pAsset = pCurator->GetSubAsset(assetGuid);
    if (!pAsset.isValid())
      return PL_FAILURE;

    plAssetInfo* pInfo = pAsset->m_pAssetInfo;
    sDocumentPath = pInfo->m_Path.GetAbsolutePath();
    sOutput = pInfo->GetManager()->GetAbsoluteOutputFileName(pInfo->m_pDocumentTypeDescriptor, sDocumentPath, "");
  }

  // only when the output is out of date
  const plTransformStatus status = pCurator->TransformAsset(assetGuid, plTransformFlags::None);
  if (status.Failed())
  {
    plLog::Error("Play Scenario '{}': {}", sDocumentPath, status.m_sMessage);
    return PL_FAILURE;
  }

  plFileReader file;
  if (file.Open(sOutput).Failed())
    return PL_FAILURE;

  // the asset header the curator writes in front of every output
  plAssetFileHeader header;
  if (header.Read(file).Failed())
    return PL_FAILURE;

  plUInt8 uiVersion = 0;
  file >> uiVersion;
  if (uiVersion != s_uiOutputVersion)
    return PL_FAILURE;

  out_desc = plPlayScenarioDesc();
  plReflectionSerializer::ReadObjectPropertiesFromBinary(file, *plGetStaticRTTI<plPlayScenarioDesc>(), &out_desc);
  return PL_SUCCESS;
}

void plPlayScenarioAssetDocumentManager::OnDocumentManagerEvent(const plDocumentManager::Event& e)
{
  if (e.m_Type == plDocumentManager::Event::Type::DocumentWindowRequested && e.m_pDocument->GetDynamicRTTI() == plGetStaticRTTI<plPlayScenarioAssetDocument>())
    new plPlayScenarioAssetDocumentWindow(e.m_pDocument);
}

void plPlayScenarioAssetDocumentManager::InternalCreateDocument(plStringView sDocumentTypeName, plStringView sPath, bool bCreateNewDocument,
  plDocument*& out_pDocument, const plDocumentObject* pOpenContext)
{
  PL_IGNORE_UNUSED(sDocumentTypeName);
  PL_IGNORE_UNUSED(bCreateNewDocument);
  PL_IGNORE_UNUSED(pOpenContext);
  out_pDocument = new plPlayScenarioAssetDocument(sPath);
}

void plPlayScenarioAssetDocumentManager::InternalGetSupportedDocumentTypes(plDynamicArray<const plDocumentTypeDescriptor*>& inout_documentTypes) const
{
  inout_documentTypes.PushBack(&m_DocTypeDesc);
}

//////////////////////////////////////////////////////////////////////////

plPlayScenarioAssetDocumentWindow::plPlayScenarioAssetDocumentWindow(plDocument* pDocument)
  : plDocumentWindow(pDocument)
{
  AddPropertiesPanel({"PlayScenarioDockWidget", "Play Scenario"});
  pDocument->GetSelectionManager()->SetSelection(pDocument->GetObjectManager()->GetRootObject()->GetChildren()[0]);
}
