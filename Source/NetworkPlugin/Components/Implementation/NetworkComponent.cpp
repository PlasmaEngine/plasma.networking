#include <NetworkPlugin/NetworkPluginPCH.h>

#include <NetworkPlugin/Components/NetworkComponent.h>
#include <NetworkPlugin/Core/NetworkSerialize.h>
#include <NetworkPlugin/Core/NetworkObjectManager.h>
#include <Core/World/World.h>
#include <NetworkPlugin/WorldModule/NetworkWorldModule.h>

PL_BEGIN_COMPONENT_TYPE(plNetworkComponent, 1 /* version */, plComponentMode::Dynamic)
PL_END_COMPONENT_TYPE

void plNetworkComponent::OnSimulationStarted()
{
  plComponent::OnSimulationStarted();

  // Try to get the network module and register
  // Use GetOrCreateModule to ensure the module exists
  m_pNetworkModule = GetWorld()->GetOrCreateModule<plNetworkWorldModule>();

  if (m_pNetworkModule)
  {
    m_pNetworkModule->RegisterNetworkComponent(this);
  }
}

void plNetworkComponent::Deinitialize()
{
  // Unregister from network module
  if (m_pNetworkModule)
  {
    m_pNetworkModule->RemoveNetworkComponent(this);
  }

  plComponent::Deinitialize();
}

void plNetworkComponent::OnNetworkStateChanged(plNetworkConnectionState::Enum state)
{
  if (state == plNetworkConnectionState::Connected)
  {
    // If we didn't have the network module during simulation start, get it now
    if (!m_pNetworkModule)
    {
      m_pNetworkModule = GetWorld()->GetModule<plNetworkWorldModule>();

      // Register now if we weren't registered before
      if (m_pNetworkModule)
      {
        m_pNetworkModule->RegisterNetworkComponent(this);
      }
    }
  }
}

bool plNetworkComponent::IsLocallyOwned() const
{
  if (!m_pNetworkModule || m_uiNetID == 0)
    return false;

  const plNetworkObjectManager* pObjectManager = m_pNetworkModule->GetObjectManager();
  if (!pObjectManager)
    return false;

  // Owner client ID 0 is the server itself, so "no entry" must be told apart
  // from "owned by the server" via the object info, not the owner id value.
  const plNetworkObjectInfo* pInfo = m_pNetworkModule->FindOwningObject(this);

  if (pInfo == nullptr)
    return false;

  return pInfo->m_uiOwnerClientID == m_pNetworkModule->GetLocalClientID();
}

void plNetworkComponent::NetworkSerialize(plNetworkMessage& msg)
{
  // Default implementation: serialize all properties marked with plNetSerializeAttribute. A type whose properties
  // have replication conditions or targets uses the bitmask format, which leaves out what this recipient must not get.
  if (plNetworkSerializer::HasFilteredProperties(GetDynamicRTTI()))
  {
    plNetworkSerializeContext ctx;
    ctx.m_bIsInitialSync = m_bSerializeInitialSync;
    ctx.m_uiRecipientClientID = m_uiSerializeRecipientClientID;
    ctx.m_uiOwnerClientID = m_pNetworkModule ? m_pNetworkModule->GetOwnerClientID(this) : 0;
    plNetworkSerializer::SerializePropertiesWithContext(this, msg, ctx);
    return;
  }

  plNetworkSerializer::SerializeProperties(this, msg);
}

void plNetworkComponent::NetworkSerializeForClient(plNetworkMessage& msg, plUInt32 uiRecipientClientID, bool bInitialSync)
{
  m_uiSerializeRecipientClientID = uiRecipientClientID;
  m_bSerializeInitialSync = bInitialSync;
  NetworkSerialize(msg);
  m_uiSerializeRecipientClientID = 0;
  m_bSerializeInitialSync = false;
}

bool plNetworkComponent::RequiresPerRecipientSerialization() const
{
  return plNetworkSerializer::HasPerRecipientProperties(GetDynamicRTTI());
}

void plNetworkComponent::NetworkRelayForClient(plNetworkMessage& in_received, plNetworkMessage& out_msg, plUInt32 uiRecipientClientID)
{
  // An owner's upload carries every property; the other clients must not get its owner-only ones.
  if (plNetworkSerializer::HasPerRecipientProperties(GetDynamicRTTI()))
  {
    plNetworkSerializeContext ctx;
    ctx.m_uiRecipientClientID = uiRecipientClientID;
    ctx.m_uiOwnerClientID = m_pNetworkModule ? m_pNetworkModule->GetOwnerClientID(this) : 0;
    plNetworkSerializer::RelayPropertiesWithContext(GetDynamicRTTI(), in_received, out_msg, ctx);
    return;
  }

  out_msg.WriteBytes(in_received.m_pBuffer + in_received.m_uiPosition, in_received.GetRemainingBytes());
}

void plNetworkComponent::NetworkDeserialize(plNetworkMessage& msg)
{
  // Default implementation: deserialize all properties marked with plNetSerializeAttribute, in the format
  // NetworkSerialize wrote them.
  if (plNetworkSerializer::HasFilteredProperties(GetDynamicRTTI()))
  {
    plNetworkSerializer::DeserializePropertiesWithContext(this, msg);
    return;
  }

  plNetworkSerializer::DeserializeProperties(this, msg);
}
