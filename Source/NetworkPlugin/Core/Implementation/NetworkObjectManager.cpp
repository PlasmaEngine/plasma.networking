#include <NetworkPlugin/NetworkPluginPCH.h>

#include <NetworkPlugin/Core/NetworkObjectManager.h>
#include <NetworkPlugin/Core/NetworkMessages.h>
#include <NetworkPlugin/WorldModule/NetworkWorldModule.h>
#include <NetworkPlugin/Core/NetworkPeer.h>
#include <NetworkPlugin/Components/NetworkComponent.h>

#include <Core/Prefabs/PrefabResource.h>
#include <Core/WorldSerializer/WorldReader.h>
#include <Foundation/IO/MemoryStream.h>

plNetworkObjectManager::plNetworkObjectManager()
{
}

plNetworkObjectManager::~plNetworkObjectManager()
{
  Shutdown();
}

void plNetworkObjectManager::Initialize(plNetworkWorldModule* pNetworkModule)
{
  PL_ASSERT_DEV(pNetworkModule != nullptr, "NetworkWorldModule cannot be null");
  m_pNetworkModule = pNetworkModule;
  m_uiNextNetworkID = 1;
}

void plNetworkObjectManager::Shutdown()
{  // Clear all tracked objects (don't destroy them, let world handle that)
  m_NetworkObjects.Clear();
  m_ObjectToNetworkID.Clear();
  m_pNetworkModule = nullptr;
}

void plNetworkObjectManager::ResetSession(bool bDeleteObjects)
{
  // Objects spawned through the session belong to it, on the server and on every client.
  if (bDeleteObjects && m_pNetworkModule && m_pNetworkModule->GetWorld())
  {
    for (auto it = m_NetworkObjects.GetIterator(); it.IsValid(); ++it)
      m_pNetworkModule->GetWorld()->DeleteObjectDelayed(it.Value().m_hGameObject);
  }

  m_NetworkObjects.Clear();
  m_ObjectToNetworkID.Clear();
  m_uiNextNetworkID = 1;
}

//////////////////////////////////////////////////////////////////////////
// Prefab Registration
//////////////////////////////////////////////////////////////////////////

void plNetworkObjectManager::RegisterNetworkPrefab(const plHashedString& sPrefabGuid, plUInt32 uiPrefabID)
{
  if (uiPrefabID == 0)
  {
    // Auto-generate ID based on hash (use full 32 bits for better collision resistance)
    uiPrefabID = static_cast<plUInt32>(sPrefabGuid.GetHash() & 0xFFFFFFFF);
    // Ensure non-zero ID
    if (uiPrefabID == 0)
      uiPrefabID = 1;
  }

  m_RegisteredPrefabs[sPrefabGuid] = uiPrefabID;
  m_PrefabIDToGuid[uiPrefabID] = sPrefabGuid;

  plLog::Dev("PL Net: Registered network prefab '{}' with ID {}", sPrefabGuid.GetString(), uiPrefabID);
}

void plNetworkObjectManager::UnregisterNetworkPrefab(const plHashedString& sPrefabGuid)
{
  plUInt32 prefabID = 0;
  if (m_RegisteredPrefabs.TryGetValue(sPrefabGuid, prefabID))
  {
    m_PrefabIDToGuid.Remove(prefabID);
    m_RegisteredPrefabs.Remove(sPrefabGuid);
  }
}

bool plNetworkObjectManager::IsNetworkPrefab(const plHashedString& sPrefabGuid) const
{
  return m_RegisteredPrefabs.Contains(sPrefabGuid);
}

//////////////////////////////////////////////////////////////////////////
// Spawning
//////////////////////////////////////////////////////////////////////////

plUInt32 plNetworkObjectManager::GenerateNetworkID()
{
  return m_uiNextNetworkID++;
}

plUInt32 plNetworkObjectManager::SpawnNetworkObject(
  const plHashedString& sPrefabGuid,
  const plTransform& transform,
  plUInt32 uiOwnerClientID,
  plNetworkObjectRole::Enum authority)
{
  return SpawnNetworkObject(sPrefabGuid, transform, plGameObjectHandle(), uiOwnerClientID, authority);
}

plUInt32 plNetworkObjectManager::SpawnNetworkObject(
  const plHashedString& sPrefabGuid,
  const plTransform& localTransform,
  plGameObjectHandle hParent,
  plUInt32 uiOwnerClientID,
  plNetworkObjectRole::Enum authority)
{
  if (!m_pNetworkModule)
  {
    plLog::Error("PL Net: Cannot spawn - NetworkObjectManager not initialized");
    return 0;
  }

  // Only server/host can spawn objects
  if (!m_pNetworkModule->IsServer() && !m_pNetworkModule->IsHost())
  {
    plLog::Warning("PL Net: Only server can spawn network objects");
    return 0;
  }

  // Broadcast spawn validation message -- handlers can set m_bAllowSpawn to false to reject
  {
    plMsgNetworkValidateSpawn validateMsg;
    validateMsg.m_uiClientID = uiOwnerClientID;
    validateMsg.m_sPrefabGuid = sPrefabGuid;
    m_pNetworkModule->BroadcastToNetworkComponents(validateMsg);
    if (!validateMsg.m_bAllowSpawn)
    {
      plLog::Warning("PL Net: Spawn validation rejected for prefab '{}'", sPrefabGuid.GetString());
      return 0;
    }
  }

  // Check if prefab is registered
  if (!IsNetworkPrefab(sPrefabGuid))
  {
    // Clients only accept registered prefab IDs, so an unregistered spawn would disconnect every client.
    plLog::Warning("PL Net: Prefab '{}' is not registered for network spawning", sPrefabGuid.GetString());
    return 0;
  }

  if (m_uiNextNetworkID > MaxObjectNetID)
  {
    plLog::Error("PL Net: Cannot spawn '{}': all {} object NetIDs of this session are used", sPrefabGuid.GetString(), MaxObjectNetID);
    return 0;
  }

  const plUInt32 networkID = GenerateNetworkID();
  plGameObject* pObject = SpawnPrefabInternal(sPrefabGuid, localTransform, hParent);
  if (!pObject)
  {
    plLog::Error("PL Net: Failed to spawn prefab '{}'", sPrefabGuid.GetString());
    return 0;
  }

  // Create network object info
  plNetworkObjectInfo info;
  info.m_uiNetworkID = networkID;
  info.m_hGameObject = pObject->GetHandle();
  info.m_uiOwnerClientID = uiOwnerClientID;
  info.m_Authority = authority;
  info.m_sPrefabGuid = sPrefabGuid;
  info.m_SpawnTime = plNetworkClock::Now();

  // Store in tracking tables
  m_NetworkObjects[networkID] = info;
  m_ObjectToNetworkID[pObject->GetHandle()] = networkID;
  AssignComponentNetIDs(pObject, networkID);

  // The parent only exists on the server. Peers instantiate the same prefab without a parent,
  // so send the world placement of the prefab, before its own authored root offset is applied.
  plTransform placement = localTransform;
  if (plGameObject* pParent = pObject->GetParent())
  {
    pParent->UpdateGlobalTransform();
    placement = plTransform::MakeGlobalTransform(pParent->GetGlobalTransform(), localTransform);
  }

  // Broadcast post-spawn message to all network components
  {
    plMsgNetworkObjectSpawned spawnedMsg;
    spawnedMsg.m_pSpawnedObject = pObject;
    spawnedMsg.m_uiNetworkID = networkID;
    spawnedMsg.m_uiOwnerClientID = uiOwnerClientID;
    m_pNetworkModule->BroadcastToNetworkComponents(spawnedMsg);
  }

  // Broadcast spawn to all connected clients
  BroadcastSpawn(info, placement);

  plLog::Dev("PL Net: Spawned network object {} (prefab: {}, owner: {})",
    networkID, sPrefabGuid.GetString(), uiOwnerClientID);

  return networkID;
}

plGameObject* plNetworkObjectManager::SpawnPrefabInternal(
  const plHashedString& sPrefabGuid,
  const plTransform& transform,
  plGameObjectHandle hParent)
{
  if (!m_pNetworkModule)
    return nullptr;

  plWorld* pWorld = m_pNetworkModule->GetWorld();
  if (!pWorld)
    return nullptr;

  // Load the prefab resource
  plPrefabResourceHandle hPrefab = plResourceManager::LoadResource<plPrefabResource>(sPrefabGuid.GetString());
  if (!hPrefab.IsValid())
  {
    plLog::Error("PL Net: Failed to load prefab resource '{}'", sPrefabGuid.GetString());
    return nullptr;
  }

  plResourceLock<plPrefabResource> pPrefab(hPrefab, plResourceAcquireMode::BlockTillLoaded);
  if (pPrefab.GetAcquireResult() != plResourceAcquireResult::Final)
  {
    plLog::Error("PL Net: Failed to acquire prefab resource '{}'", sPrefabGuid.GetString());
    return nullptr;
  }

  // Instantiate the prefab
  plPrefabInstantiationOptions options;
  options.m_hParent = hParent;
  options.m_bForceDynamic = true; // Network objects should be dynamic

  plDynamicArray<plGameObject*> createdObjects;
  options.m_pCreatedRootObjectsOut = &createdObjects;

  pPrefab->InstantiatePrefab(*pWorld, transform, options, nullptr);

  if (createdObjects.IsEmpty())
  {
    plLog::Error("PL Net: Prefab '{}' created no objects", sPrefabGuid.GetString());
    return nullptr;
  }

  return createdObjects[0];
}

bool plNetworkObjectManager::DespawnNetworkObject(plUInt32 uiNetworkID)
{
  if (!m_pNetworkModule)
    return false;

  // Only server/host can despawn
  if (!m_pNetworkModule->IsServer() && !m_pNetworkModule->IsHost())
  {
    plLog::Warning("PL Net: Only server can despawn network objects");
    return false;
  }

  plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    plLog::Warning("PL Net: Cannot despawn unknown network object {}", uiNetworkID);
    return false;
  }

  // Broadcast despawn to clients first
  BroadcastDespawn(uiNetworkID);

  // Destroy the game object
  plWorld* pWorld = m_pNetworkModule->GetWorld();
  if (pWorld)
  {
    plGameObject* pObject = nullptr;
    if (pWorld->TryGetObject(pInfo->m_hGameObject, pObject))
    {
      pWorld->DeleteObjectDelayed(pInfo->m_hGameObject);
    }
  }

  // Remove from tracking
  m_ObjectToNetworkID.Remove(pInfo->m_hGameObject);
  m_NetworkObjects.Remove(uiNetworkID);

  plLog::Dev("PL Net: Despawned network object {}", uiNetworkID);

  return true;
}

void plNetworkObjectManager::DespawnObjectsOwnedBy(plUInt32 uiClientID)
{
  plDynamicArray<plUInt32> objectsToDespawn;

  for (auto it = m_NetworkObjects.GetIterator(); it.IsValid(); ++it)
  {
    if (it.Value().m_uiOwnerClientID == uiClientID)
    {
      objectsToDespawn.PushBack(it.Key());
    }
  }

  for (plUInt32 networkID : objectsToDespawn)
  {
    DespawnNetworkObject(networkID);
  }

  plLog::Dev("PL Net: Despawned {} objects owned by client {}", objectsToDespawn.GetCount(), uiClientID);
}

//////////////////////////////////////////////////////////////////////////
// Ownership & Authority
//////////////////////////////////////////////////////////////////////////

bool plNetworkObjectManager::TransferOwnership(plUInt32 uiNetworkID, plUInt32 uiNewOwnerClientID)
{
  plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return false;
  }

  plUInt32 oldOwner = pInfo->m_uiOwnerClientID;
  if (oldOwner != uiNewOwnerClientID && m_pNetworkModule)
    m_pNetworkModule->GetPredictionManager()->ResetObject(uiNetworkID);
  pInfo->m_uiOwnerClientID = uiNewOwnerClientID;

  // Every admitted client learns the new owner.
  if (m_pNetworkModule && m_pNetworkModule->GetPeer() && !m_pNetworkModule->IsClient())
  {
    plNetworkPeer* pPeer = m_pNetworkModule->GetPeer();
    plNetworkMessage msg = pPeer->BeginSendMessage();

    msg.WriteUInt8(plNetworkMessageIDs::ObjectRole);
    msg.WriteUInt32(uiNetworkID);
    msg.WriteUInt32(uiNewOwnerClientID);
    msg.WriteUInt8(static_cast<plUInt8>(pInfo->m_Authority.GetValue()));

    msg.SetChannelType(plNetworkChannelTypeEnum::ReliableOrdered);
    m_pNetworkModule->SendToConnectedClients(msg).IgnoreResult();
  }

  plLog::Dev("PL Net: Transferred ownership of object {} from {} to {}",
    uiNetworkID, oldOwner, uiNewOwnerClientID);

  return true;
}

bool plNetworkObjectManager::SetAuthority(plUInt32 uiNetworkID, plNetworkObjectRole::Enum authority)
{
  plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return false;
  }

  pInfo->m_Authority = authority;
  return true;
}

plUInt32 plNetworkObjectManager::GetOwner(plUInt32 uiNetworkID) const
{
  const plNetworkObjectInfo* pInfo = nullptr;
  if (m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return pInfo->m_uiOwnerClientID;
  }
  return 0;
}

plNetworkObjectRole::Enum plNetworkObjectManager::GetAuthority(plUInt32 uiNetworkID) const
{
  const plNetworkObjectInfo* pInfo = nullptr;
  if (m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return pInfo->m_Authority;
  }
  return plNetworkObjectRole::None;
}

bool plNetworkObjectManager::HasAuthority(plUInt32 uiNetworkID, plUInt32 uiClientID) const
{
  const plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return false;
  }

  switch (pInfo->m_Authority.GetValue())
  {
    case plNetworkObjectRole::OwnedAuthoritative:
      return pInfo->m_uiOwnerClientID == uiClientID;

    case plNetworkObjectRole::Replicated:
      // Only server has authority
      return uiClientID == m_pNetworkModule->GetServerClientID();

    case plNetworkObjectRole::ReplicatedSimulated:
      // Owner or server can modify
      return pInfo->m_uiOwnerClientID == uiClientID ||
             uiClientID == m_pNetworkModule->GetServerClientID();

    default:
      return false;
  }
}

//////////////////////////////////////////////////////////////////////////
// Object Lookup
//////////////////////////////////////////////////////////////////////////

const plNetworkObjectInfo* plNetworkObjectManager::GetObjectInfo(plUInt32 uiNetworkID) const
{
  const plNetworkObjectInfo* pInfo = nullptr;
  m_NetworkObjects.TryGetValue(uiNetworkID, pInfo);
  return pInfo;
}

plUInt32 plNetworkObjectManager::GetNetworkID(plGameObjectHandle hObject) const
{
  plUInt32 networkID = 0;
  m_ObjectToNetworkID.TryGetValue(hObject, networkID);
  return networkID;
}

plGameObjectHandle plNetworkObjectManager::GetGameObject(plUInt32 uiNetworkID) const
{
  const plNetworkObjectInfo* pInfo = nullptr;
  if (m_NetworkObjects.TryGetValue(uiNetworkID, pInfo))
  {
    return pInfo->m_hGameObject;
  }
  return plGameObjectHandle();
}

//////////////////////////////////////////////////////////////////////////
// Message Handling
//////////////////////////////////////////////////////////////////////////

void plNetworkObjectManager::BroadcastSpawn(const plNetworkObjectInfo& info, const plTransform& transform)
{
  if (!m_pNetworkModule || !m_pNetworkModule->GetPeer())
    return;

  // Initial state is serialized per recipient, so every client gets its own spawn message.
  plHybridArray<plNetworkClient*, 32> clients;
  m_pNetworkModule->GetConnectedClients(clients);
  for (plNetworkClient* pClient : clients)
    SendSpawnToClient(info, transform, pClient->m_uiClientID);
}

void plNetworkObjectManager::SendSpawnToClient(const plNetworkObjectInfo& info, const plTransform& transform, plUInt32 uiClientID)
{
  if (!m_pNetworkModule || !m_pNetworkModule->GetPeer())
    return;

  plNetworkClient* pClient = m_pNetworkModule->GetClient(uiClientID);
  if (!pClient)
    return;

  plGameObject* pObject = nullptr;
  m_pNetworkModule->GetWorld()->TryGetObject(info.m_hGameObject, pObject);

  plHybridArray<plNetworkComponent*, 16> components;
  GetSpawnedComponents(pObject, components);

  plNetworkPeer* pPeer = m_pNetworkModule->GetPeer();
  plNetworkMessage msg = pPeer->BeginSendMessage();

  msg.WriteUInt8(plNetworkMessageIDs::ObjectSpawn);
  msg.WriteUInt32(info.m_uiNetworkID);
  msg.WriteUInt32(info.m_uiOwnerClientID);
  msg.WriteUInt8(static_cast<plUInt8>(info.m_Authority.GetValue()));

  plUInt32 prefabID = 0;
  m_RegisteredPrefabs.TryGetValue(info.m_sPrefabGuid, prefabID);
  msg.WriteUInt32(prefabID);

  msg.WriteVec3(transform.m_vPosition);
  msg.WriteQuat(transform.m_qRotation);
  msg.WriteVec3(transform.m_vScale);

  // The initial state of every component, length-prefixed and in slot order. One that does not fit follows on its own.
  plHybridArray<plNetworkComponent*, 4> overflow;
  msg.WriteUInt16(static_cast<plUInt16>(components.GetCount()));
  for (plNetworkComponent* pComponent : components)
  {
    plNetworkMessage state = pPeer->BeginSendMessage();
    pComponent->NetworkSerializeForClient(state, uiClientID, true);

    const bool bFits = !state.HasWriteError() && state.m_uiLength <= 0xFFFF &&
                       msg.m_uiPosition + sizeof(plUInt16) + state.m_uiLength + sizeof(plUInt16) * components.GetCount() <= msg.m_uiBufferSize;
    if (!bFits)
    {
      msg.WriteUInt16(0);
      overflow.PushBack(pComponent);
      continue;
    }

    msg.WriteUInt16(static_cast<plUInt16>(state.m_uiLength));
    if (state.m_uiLength > 0)
      msg.WriteBytes(state.m_pBuffer, state.m_uiLength);
  }

  msg.SetChannelType(plNetworkChannelTypeEnum::ReliableOrdered);
  m_pNetworkModule->SendToClient(msg, uiClientID).IgnoreResult();

  // Reliable ordered, so these arrive after the spawn; the client holds them until the component starts.
  for (plNetworkComponent* pComponent : overflow)
    m_pNetworkModule->SyncComponentStateToClient(pComponent, pClient);
}

void plNetworkObjectManager::GetSpawnedComponents(plGameObject* pRoot, plDynamicArray<plNetworkComponent*>& out_components)
{
  if (pRoot == nullptr)
    return;

  for (plComponent* pComponent : pRoot->GetComponents())
  {
    if (pComponent->IsInstanceOf<plNetworkComponent>())
      out_components.PushBack(static_cast<plNetworkComponent*>(pComponent));
  }

  for (auto it = pRoot->GetChildren(); it.IsValid(); ++it)
    GetSpawnedComponents(it, out_components);
}

void plNetworkObjectManager::AssignComponentNetIDs(plGameObject* pRoot, plUInt32 uiObjectNetID)
{
  plHybridArray<plNetworkComponent*, 16> components;
  GetSpawnedComponents(pRoot, components);

  if (components.GetCount() > MaxComponentSlots)
  {
    plLog::Error("PL Net: Object {} has {} network components; only the first {} replicate", uiObjectNetID, components.GetCount(), MaxComponentSlots);
    components.SetCount(MaxComponentSlots);
  }

  for (plUInt32 uiSlot = 0; uiSlot < components.GetCount(); ++uiSlot)
    components[uiSlot]->SetNetID(MakeComponentNetID(uiObjectNetID, uiSlot));
}

void plNetworkObjectManager::BroadcastDespawn(plUInt32 uiNetworkID)
{
  if (!m_pNetworkModule || !m_pNetworkModule->GetPeer())
    return;

  plNetworkPeer* pPeer = m_pNetworkModule->GetPeer();
  plNetworkMessage msg = pPeer->BeginSendMessage();

  msg.WriteUInt8(plNetworkMessageIDs::ObjectDespawn);
  msg.WriteUInt32(uiNetworkID);

  msg.SetChannelType(plNetworkChannelTypeEnum::ReliableOrdered);
  m_pNetworkModule->SendToConnectedClients(msg).IgnoreResult();
}

void plNetworkObjectManager::HandleSpawnMessage(plNetworkMessage& msg)
{
  if (!m_pNetworkModule)
    return;

  // Only clients should handle spawn messages
  if (!m_pNetworkModule->IsClient())
    return;

  plUInt32 networkID = msg.ReadUInt32();
  plUInt32 ownerClientID = msg.ReadUInt32();
  plNetworkObjectRole::Enum authority = static_cast<plNetworkObjectRole::Enum>(msg.ReadUInt8());
  plUInt32 prefabID = msg.ReadUInt32();

  if (m_NetworkObjects.Contains(networkID))
  {
    plLog::Dev("PL Net: Ignoring duplicate spawn for object {}", networkID);
    return;
  }

  plHashedString prefabGuid;
  if (prefabID != 0)
  {
    if (!m_PrefabIDToGuid.TryGetValue(prefabID, prefabGuid))
    {
      plLog::Error("PL Net: Unknown prefab ID {} in spawn message", prefabID);
      return;
    }
  }
  else
  {
    // Remote paths are not an asset whitelist. Both peers must register the prefab ID.
    msg.MarkReadError();
    return;
  }

  plVec3 position = msg.ReadVec3();
  plQuat rotation = msg.ReadQuat();
  plVec3 scale = msg.ReadVec3();
  if (msg.HasReadError() || networkID == 0 || networkID > MaxObjectNetID || authority > plNetworkObjectRole::ReplicatedSimulated ||
      !position.IsValid() || !rotation.IsValid() || !scale.IsValid())
  {
    msg.MarkReadError();
    return;
  }

  // The initial state of each component in slot order; all of it is validated before anything is created.
  const plUInt16 uiStateCount = msg.ReadUInt16();
  if (msg.HasReadError() || uiStateCount > MaxComponentSlots)
  {
    msg.MarkReadError();
    return;
  }

  plHybridArray<plArrayPtr<const plUInt8>, 16> states;
  for (plUInt16 i = 0; i < uiStateCount; ++i)
  {
    const plUInt16 uiLength = msg.ReadUInt16();
    const plUInt8* pState = uiLength > 0 ? static_cast<const plUInt8*>(msg.SkipBytes(uiLength)) : nullptr;
    if (msg.HasReadError())
      return;

    states.PushBack(plArrayPtr<const plUInt8>(pState, uiLength));
  }

  plTransform transform;
  transform.m_vPosition = position;
  transform.m_qRotation = rotation;
  transform.m_vScale = scale;

  plGameObject* pObject = SpawnPrefabInternal(prefabGuid, transform, plGameObjectHandle());
  if (!pObject)
  {
    plLog::Error("PL Net: Failed to spawn replicated object {}", networkID);
    return;
  }

  // Track the object
  plNetworkObjectInfo info;
  info.m_uiNetworkID = networkID;
  info.m_hGameObject = pObject->GetHandle();
  info.m_uiOwnerClientID = ownerClientID;
  info.m_Authority = authority;
  info.m_sPrefabGuid = prefabGuid;
  info.m_SpawnTime = plNetworkClock::Now();

  m_NetworkObjects[networkID] = info;
  m_ObjectToNetworkID[pObject->GetHandle()] = networkID;
  AssignComponentNetIDs(pObject, networkID);

  // The components start on a later update; their initial state waits for them.
  plHybridArray<plNetworkComponent*, 16> components;
  GetSpawnedComponents(pObject, components);
  if (components.GetCount() != states.GetCount())
    plLog::Warning("PL Net: Object {} has {} network components here and {} on the server; check that both use the same prefab", networkID, components.GetCount(), states.GetCount());

  for (plUInt32 i = 0; i < plMath::Min(components.GetCount(), states.GetCount()); ++i)
  {
    if (!states[i].IsEmpty())
      m_pNetworkModule->HoldStateForComponent(components[i]->GetNetID(), m_pNetworkModule->GetServerClientID(), states[i]);
  }

  // Update next network ID to avoid conflicts
  if (networkID >= m_uiNextNetworkID)
  {
    m_uiNextNetworkID = networkID + 1;
  }

  // Broadcast post-spawn message to all network components
  {
    plMsgNetworkObjectSpawned spawnedMsg;
    spawnedMsg.m_pSpawnedObject = pObject;
    spawnedMsg.m_uiNetworkID = networkID;
    spawnedMsg.m_uiOwnerClientID = ownerClientID;
    m_pNetworkModule->BroadcastToNetworkComponents(spawnedMsg);
  }

  plLog::Dev("PL Net: Spawned replicated object {} (owner: {})", networkID, ownerClientID);
}

void plNetworkObjectManager::HandleDespawnMessage(plNetworkMessage& msg)
{
  if (!m_pNetworkModule)
    return;

  // Only clients should handle despawn messages
  if (!m_pNetworkModule->IsClient())
    return;

  plUInt32 networkID = msg.ReadUInt32();
  if (msg.HasReadError())
    return;

  plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(networkID, pInfo))
  {
    plLog::Warning("PL Net: Received despawn for unknown object {}", networkID);
    return;
  }

  // Destroy the game object
  plWorld* pWorld = m_pNetworkModule->GetWorld();
  if (pWorld)
  {
    plGameObject* pObject = nullptr;
    if (pWorld->TryGetObject(pInfo->m_hGameObject, pObject))
    {
      pWorld->DeleteObjectDelayed(pInfo->m_hGameObject);
    }
  }

  // Remove from tracking
  m_ObjectToNetworkID.Remove(pInfo->m_hGameObject);
  m_NetworkObjects.Remove(networkID);

  plLog::Dev("PL Net: Despawned replicated object {}", networkID);
}

void plNetworkObjectManager::HandleOwnershipMessage(plNetworkMessage& msg)
{
  if (!m_pNetworkModule || !m_pNetworkModule->IsClient())
    return;
  plUInt32 networkID = msg.ReadUInt32();
  plUInt32 newOwnerClientID = msg.ReadUInt32();
  plNetworkObjectRole::Enum authority = static_cast<plNetworkObjectRole::Enum>(msg.ReadUInt8());
  if (msg.HasReadError() || authority > plNetworkObjectRole::ReplicatedSimulated)
  {
    msg.MarkReadError();
    return;
  }

  plNetworkObjectInfo* pInfo = nullptr;
  if (!m_NetworkObjects.TryGetValue(networkID, pInfo))
  {
    plLog::Warning("PL Net: Received ownership change for unknown object {}", networkID);
    return;
  }

  if (pInfo->m_uiOwnerClientID != newOwnerClientID)
    m_pNetworkModule->GetPredictionManager()->ResetObject(networkID);
  pInfo->m_uiOwnerClientID = newOwnerClientID;
  pInfo->m_Authority = authority;

  plLog::Dev("PL Net: Object {} ownership changed to client {}", networkID, newOwnerClientID);
}

void plNetworkObjectManager::SyncAllObjectsToClient(plUInt32 uiClientID)
{
  if (!m_pNetworkModule)
    return;

  plWorld* pWorld = m_pNetworkModule->GetWorld();
  if (!pWorld)
    return;

  plLog::Dev("PL Net: Syncing {} objects to client {}", m_NetworkObjects.GetCount(), uiClientID);

  for (auto it = m_NetworkObjects.GetIterator(); it.IsValid(); ++it)
  {
    const plNetworkObjectInfo& info = it.Value();

    plGameObject* pObject = nullptr;
    if (pWorld->TryGetObject(info.m_hGameObject, pObject))
    {
      pObject->UpdateGlobalTransform();
      plTransform transform = pObject->GetGlobalTransform();
      SendSpawnToClient(info, transform, uiClientID);
    }
  }
}

void plNetworkObjectManager::CleanupDestroyedObjects()
{
  if (!m_pNetworkModule)
    return;

  plWorld* pWorld = m_pNetworkModule->GetWorld();
  if (!pWorld)
    return;

  plDynamicArray<plUInt32> toRemove;

  for (auto it = m_NetworkObjects.GetIterator(); it.IsValid(); ++it)
  {
    plGameObject* pObject = nullptr;
    if (!pWorld->TryGetObject(it.Value().m_hGameObject, pObject))
    {
      toRemove.PushBack(it.Key());
    }
  }

  for (plUInt32 networkID : toRemove)
  {
    plNetworkObjectInfo* pInfo = nullptr;
    if (m_NetworkObjects.TryGetValue(networkID, pInfo))
    {
      m_ObjectToNetworkID.Remove(pInfo->m_hGameObject);
    }
    m_NetworkObjects.Remove(networkID);
  }
}
