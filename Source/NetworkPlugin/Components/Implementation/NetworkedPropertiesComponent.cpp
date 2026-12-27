#include <NetworkPlugin/NetworkPluginPCH.h>

#include <NetworkPlugin/Components/NetworkedPropertiesComponent.h>
#include <NetworkPlugin/Core/NetworkObjectManager.h>
#include <Core/ResourceManager/Implementation/ResourceLock.h>
#include <Core/ResourceManager/ResourceManager.h>

#include <Core/World/GameObject.h>
#include <Core/WorldSerializer/WorldReader.h>
#include <Core/WorldSerializer/WorldWriter.h>
#include <Foundation/Reflection/ReflectionUtils.h>

// clang-format off
PL_BEGIN_STATIC_REFLECTED_ENUM(plReplicateAuthority, 1)
  PL_ENUM_CONSTANTS(plReplicateAuthority::Server, plReplicateAuthority::Owner, plReplicateAuthority::Shared)
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_TYPE(plNetworkedPropertyEntry, plNoBase, 1, plRTTIDefaultAllocator<plNetworkedPropertyEntry>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("ComponentType", m_sComponentType),
    PL_MEMBER_PROPERTY("ComponentIndex", m_uiComponentIndex)->AddAttributes(new plDefaultValueAttribute(0)),
    PL_MEMBER_PROPERTY("Property", m_sProperty),
    PL_MEMBER_PROPERTY("Profile", m_sProfile)->AddAttributes(new plAssetBrowserAttribute("CompatibleAsset_NetworkReplicationProfile")),
    PL_ENUM_MEMBER_PROPERTY("Condition", plReplicateCondition, m_Condition),
    PL_ENUM_MEMBER_PROPERTY("Target", plReplicateTarget, m_Target),
    PL_ENUM_MEMBER_PROPERTY("Encoding", plNetSerializeEncoding, m_Encoding),
    PL_MEMBER_PROPERTY("Priority", m_uiPriority)->AddAttributes(new plDefaultValueAttribute(128)),
  }
  PL_END_PROPERTIES;
}
PL_END_STATIC_REFLECTED_TYPE;

PL_BEGIN_COMPONENT_TYPE(plNetworkedPropertiesComponent, 2, plComponentMode::Dynamic)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("SendRate", m_fSendRate)->AddAttributes(new plDefaultValueAttribute(20.0f), new plClampValueAttribute(1.0f, 60.0f)),
    PL_ENUM_MEMBER_PROPERTY("Authority", plReplicateAuthority, m_Authority),
    PL_MEMBER_PROPERTY("TakeOverRemotePhysics", m_bTakeOverRemotePhysics)->AddAttributes(new plDefaultValueAttribute(true)),
    PL_MEMBER_PROPERTY("InterpolationTime", m_fInterpolationTime)->AddAttributes(new plDefaultValueAttribute(0.1f), new plClampValueAttribute(0.0f, 2.0f)),
    PL_ARRAY_MEMBER_PROPERTY("Properties", m_Properties)->AddAttributes(new plMaxArraySizeAttribute(32)),
  }
  PL_END_PROPERTIES;
  PL_BEGIN_ATTRIBUTES
  {
    new plCategoryAttribute("Networking"),
  }
  PL_END_ATTRIBUTES;
}
PL_END_COMPONENT_TYPE
// clang-format on

void plNetworkedPropertiesComponent::SerializeComponent(plWorldWriter& inout_stream) const
{
  SUPER::SerializeComponent(inout_stream);
  plStreamWriter& s = inout_stream.GetStream();

  s << m_fSendRate;
  s << static_cast<plUInt8>(m_Authority.GetValue());
  s << m_bTakeOverRemotePhysics;
  s << m_fInterpolationTime;

  s << m_Properties.GetCount();
  for (const plNetworkedPropertyEntry& entry : m_Properties)
  {
    s << entry.m_sComponentType;
    s << entry.m_uiComponentIndex;
    s << entry.m_sProperty;
    s << entry.m_sProfile;
    s << static_cast<plUInt8>(entry.m_Condition.GetValue());
    s << static_cast<plUInt8>(entry.m_Target.GetValue());
    s << static_cast<plUInt8>(entry.m_Encoding.GetValue());
    s << entry.m_uiPriority;
  }
}

void plNetworkedPropertiesComponent::DeserializeComponent(plWorldReader& inout_stream)
{
  SUPER::DeserializeComponent(inout_stream);

  const plUInt32 uiVersion = inout_stream.GetComponentTypeVersion(GetStaticRTTI());
  if (uiVersion < 2)
    return; // exported before this component wrote any data; re-transform the scene

  plStreamReader& s = inout_stream.GetStream();

  s >> m_fSendRate;
  plUInt8 uiAuthority = 0;
  s >> uiAuthority;
  m_Authority = static_cast<plReplicateAuthority::Enum>(uiAuthority);
  s >> m_bTakeOverRemotePhysics;
  s >> m_fInterpolationTime;

  plUInt32 uiCount = 0;
  s >> uiCount;
  m_Properties.SetCount(uiCount);
  for (plUInt32 i = 0; i < uiCount; ++i)
  {
    plNetworkedPropertyEntry& entry = m_Properties[i];
    s >> entry.m_sComponentType;
    s >> entry.m_uiComponentIndex;
    s >> entry.m_sProperty;
    s >> entry.m_sProfile;
    plUInt8 uiCondition = 0, uiTarget = 0, uiEncoding = 0;
    s >> uiCondition;
    s >> uiTarget;
    s >> uiEncoding;
    entry.m_Condition = static_cast<plReplicateCondition::Enum>(uiCondition);
    entry.m_Target = static_cast<plReplicateTarget::Enum>(uiTarget);
    entry.m_Encoding = static_cast<plNetSerializeEncoding::Enum>(uiEncoding);
    s >> entry.m_uiPriority;
  }
}

void plNetworkedPropertiesComponent::OnSimulationStarted()
{
  plNetworkComponent::OnSimulationStarted();

  switch (m_Authority)
  {
    case plReplicateAuthority::Server:
      SetNetworkRole(plNetworkRoleEnum::Server);
      break;
    case plReplicateAuthority::Owner:
      SetNetworkRole(plNetworkRoleEnum::Client);
      break;
    case plReplicateAuthority::Shared:
    default:
      SetNetworkRole(plNetworkRoleEnum::Both);
      break;
  }

  SetChannelType(plNetworkChannelTypeEnum::ReliableOrdered);
  ResolveEntries();
}

void plNetworkedPropertiesComponent::ResolveEntries()
{
  if (m_bEntriesResolved)
    return;

  m_bEntriesResolved = true;
  m_ResolvedEntries.Clear();
  m_ResolvedEntries.SetCount(plMath::Min<plUInt32>(m_Properties.GetCount(), 32));

  if (m_Properties.GetCount() > 32)
  {
    plLog::Error("PL Net: NetworkedProperties on '{}' has {} entries; only the first 32 are supported.",
      GetOwner()->GetName(), m_Properties.GetCount());
  }

  for (plUInt32 uiEntry = 0; uiEntry < m_ResolvedEntries.GetCount(); ++uiEntry)
  {
    const plNetworkedPropertyEntry& entry = m_Properties[uiEntry];
    ResolvedEntry& resolved = m_ResolvedEntries[uiEntry];

    if (entry.m_sComponentType.IsEqual("plGameObject"))
    {
      const plAbstractProperty* pProperty = plGetStaticRTTI<plGameObject>()->FindPropertyByName(entry.m_sProperty);

      if (pProperty != nullptr && pProperty->GetCategory() == plPropertyCategory::Member)
      {
        resolved.m_pProperty = static_cast<const plAbstractMemberProperty*>(pProperty);
        resolved.m_VariantType = plNetworkSerializer::GetVariantTypeForProperty(resolved.m_pProperty);
        resolved.m_bResolved = plNetworkSerializer::IsVariantTypeSupported(resolved.m_VariantType);
        resolved.m_Kind = resolved.m_bResolved ? ResolvedEntry::Kind::Member : ResolvedEntry::Kind::Invalid;
      }
      else if (pProperty != nullptr && pProperty->GetCategory() == plPropertyCategory::Set && entry.m_sProperty.IsEqual("Tags"))
      {
        resolved.m_bResolved = true;
        resolved.m_Kind = ResolvedEntry::Kind::GameObjectTags;
      }
    }
    else
    {
      plUInt32 uiTypeIndex = 0;

      for (plComponent* pComponent : GetOwner()->GetComponents())
      {
        if (!entry.m_sComponentType.IsEqual(pComponent->GetDynamicRTTI()->GetTypeName()))
          continue;

        if (uiTypeIndex++ != entry.m_uiComponentIndex)
          continue;

        const plAbstractProperty* pProperty = pComponent->GetDynamicRTTI()->FindPropertyByName(entry.m_sProperty);
        if (pProperty == nullptr || pProperty->GetCategory() != plPropertyCategory::Member)
          break;

        resolved.m_hComponent = pComponent->GetHandle();
        resolved.m_pProperty = static_cast<const plAbstractMemberProperty*>(pProperty);
        resolved.m_VariantType = plNetworkSerializer::GetVariantTypeForProperty(resolved.m_pProperty);
        resolved.m_bResolved = plNetworkSerializer::IsVariantTypeSupported(resolved.m_VariantType);
        resolved.m_Kind = resolved.m_bResolved ? ResolvedEntry::Kind::Member : ResolvedEntry::Kind::Invalid;
        break;
      }
    }

    if (!resolved.m_bResolved)
    {
      plLog::Warning("PL Net: Could not resolve replicated property '{}[{}].{}' on '{}'; entry is disabled.",
        entry.m_sComponentType, entry.m_uiComponentIndex, entry.m_sProperty, GetOwner()->GetName());
      continue;
    }

    if (!entry.m_sProfile.IsEmpty())
    {
      // Initial state can be serialized before simulation starts. Resolve the profile once, before choosing
      // an encoding or recipient, and never substitute the general fallback for a configured profile.
      const auto handle = plResourceManager::LoadResource<plNetworkReplicationProfileResource>(entry.m_sProfile);
      plResourceLock<plNetworkReplicationProfileResource> profile(handle, plResourceAcquireMode::BlockTillLoaded_NeverFail);
      if (!profile.IsValid() || profile.GetAcquireResult() != plResourceAcquireResult::Final)
      {
        plLog::Warning("PL Net: Could not load replication profile '{}' for '{}.{}' on '{}'. This entry is disabled.",
          entry.m_sProfile, entry.m_sComponentType, entry.m_sProperty, GetOwner()->GetName());
        resolved.m_bResolved = false;
        continue;
      }
      resolved.m_Profile = profile->GetDescriptor();
      resolved.m_bHasProfile = true;
    }
    resolved.m_LastObserved = GetCurrentValue(resolved);
  }
}

plVariant plNetworkedPropertiesComponent::GetCurrentValue(const ResolvedEntry& entry) const
{
  if (!entry.m_bResolved)
    return plVariant();

  if (entry.m_Kind == ResolvedEntry::Kind::GameObjectTags)
  {
    plVariantArray tags;
    tags.Reserve(GetOwner()->GetTags().GetNumTagsSet());
    for (const plTag& tag : GetOwner()->GetTags())
      tags.PushBack(tag.GetTagString());
    return plVariant(tags);
  }

  // Sibling components may move when their manager compacts storage, or disappear while this binding survives.
  if (entry.m_hComponent.IsInvalidated())
    return plReflectionUtils::GetMemberPropertyValue(entry.m_pProperty, GetOwner());
  const plComponent* pTarget = nullptr;
  if (!GetWorld()->TryGetComponent(entry.m_hComponent, pTarget))
    return plVariant();
  return plReflectionUtils::GetMemberPropertyValue(entry.m_pProperty, pTarget);
}

plVariant plNetworkedPropertiesComponent::GetReplicatedValue(const ResolvedEntry& entry) const
{
  if (!entry.m_bInterpolating)
    return GetCurrentValue(entry);
  if (!entry.m_hComponent.IsInvalidated() && !GetWorld()->IsValidComponent(entry.m_hComponent))
    return plVariant();
  return entry.m_InterpTarget;
}

void plNetworkedPropertiesComponent::WriteValue(
  plNetworkMessage& msg, const ResolvedEntry& entry, const plVariant& value, plNetSerializeEncoding::Enum encoding) const
{
  if (entry.m_Kind == ResolvedEntry::Kind::GameObjectTags)
  {
    const plVariantArray& tags = value.Get<plVariantArray>();
    const plUInt32 uiCount = plMath::Min<plUInt32>(tags.GetCount(), 64);
    msg.WriteUInt8(static_cast<plUInt8>(uiCount));

    for (plUInt32 i = 0; i < uiCount; ++i)
      msg.WriteString(tags[i].ConvertTo<plString>());
    return;
  }

  plNetworkSerializer::WriteVariantEncoded(msg, value, encoding);
}

bool plNetworkedPropertiesComponent::IsSentTo(plUInt32 uiEntry, plUInt32 uiRecipientClientID, plUInt32 uiOwnerClientID) const
{
  // Recipient 0 is the server: an owner's upload carries every entry.
  const plNetworkReplicationProfileDescriptor settings = GetSettings(uiEntry);
  if (settings.m_Target == plReplicateTarget::OwnerOnly && uiRecipientClientID != 0 && uiRecipientClientID != uiOwnerClientID)
    return false;
  if (settings.m_Target == plReplicateTarget::NonOwner && uiRecipientClientID != 0 && uiRecipientClientID == uiOwnerClientID)
    return false;
  return true;
}

plVariant plNetworkedPropertiesComponent::ReadValue(
  plNetworkMessage& msg, const ResolvedEntry& entry, plNetSerializeEncoding::Enum encoding) const
{
  if (entry.m_Kind == ResolvedEntry::Kind::GameObjectTags)
  {
    const plUInt8 uiCount = msg.ReadUInt8();
    if (uiCount > 64)
    {
      msg.MarkReadError();
      return plVariant();
    }

    plVariantArray tags;
    tags.Reserve(uiCount);
    for (plUInt8 i = 0; i < uiCount; ++i)
      tags.PushBack(msg.ReadString());
    return msg.HasReadError() ? plVariant() : plVariant(tags);
  }

  return plNetworkSerializer::ReadVariantEncoded(msg, entry.m_VariantType, encoding);
}

void plNetworkedPropertiesComponent::ApplyValue(ResolvedEntry& entry, const plVariant& value)
{
  if (entry.m_Kind == ResolvedEntry::Kind::GameObjectTags)
  {
    plTagSet tags;
    for (const plVariant& tag : value.Get<plVariantArray>())
      tags.SetByName(tag.ConvertTo<plString>());
    GetOwner()->SetTags(tags);
    return;
  }

  void* pInstance = GetOwner();
  if (!entry.m_hComponent.IsInvalidated())
  {
    plComponent* pTarget = nullptr;
    if (!GetWorld()->TryGetComponent(entry.m_hComponent, pTarget))
      return;
    pInstance = pTarget;
  }
  if (entry.m_pProperty->GetFlags().IsSet(plPropertyFlags::IsEnum))
    plReflectionUtils::SetMemberPropertyValue(entry.m_pProperty, pInstance, value.ConvertTo<plInt64>());
  else
    plReflectionUtils::SetMemberPropertyValue(entry.m_pProperty, pInstance, value);
}

void plNetworkedPropertiesComponent::Update()
{
  if (m_pNetworkModule == nullptr || m_pNetworkModule->GetPeer() == nullptr)
    return;

  if (!m_pNetworkModule->HasLocalAuthority(this))
  {
    // passive peer: keep local physics from fighting the replicated values, blend received values in
    if (m_bTakeOverRemotePhysics && !m_bRemotePhysicsTakenOver && m_pNetworkModule->IsConnected() && ReplicatesOwnerTransform())
      TakeOverRemotePhysics();

    TickInterpolation();
    return;
  }

  // Polls on a fixed step, so the poll and the network tick at the same rate do not drift apart and skip every other tick.
  const plTime now = plNetworkClock::Now();
  const plTime interval = plTime::MakeFromSeconds(m_fSendRate > 0.0f ? 1.0 / m_fSendRate : 0.05);
  if (now - m_LastPollTime < interval)
    return;
  m_LastPollTime = plMath::Max(m_LastPollTime + interval, now - interval);

  bool bNeedsReplication = m_bThrottledChangePending;
  m_bThrottledChangePending = false;
  plUInt8 uiBestPriority = 255;
  for (plUInt32 i = 0; i < m_ResolvedEntries.GetCount(); ++i)
  {
    ResolvedEntry& resolved = m_ResolvedEntries[i];
    const plNetworkReplicationProfileDescriptor settings = GetSettings(i);
    uiBestPriority = plMath::Min(uiBestPriority, settings.m_uiPriority);
    if (!resolved.m_bResolved || settings.m_Condition == plReplicateCondition::InitialOnly)
      continue;

    const plVariant current = GetCurrentValue(resolved);
    if (!current.IsValid())
      continue;

    if (settings.m_Condition == plReplicateCondition::Always || !resolved.m_LastObserved.IsValid() || current != resolved.m_LastObserved)
    {
      bNeedsReplication = true;
      resolved.m_LastObserved = current;
    }
  }

  if (GetNetID() != 0 && uiBestPriority != 255)
  {
    const plNetworkPriority::Enum priority = uiBestPriority <= 51 ? plNetworkPriority::Critical :
      uiBestPriority <= 102 ? plNetworkPriority::High :
      uiBestPriority <= 153 ? plNetworkPriority::Normal :
      uiBestPriority <= 204 ? plNetworkPriority::Low : plNetworkPriority::VeryLow;
    m_pNetworkModule->GetBandwidthManager()->SetComponentPriority(GetNetID(), priority);
  }

  if (bNeedsReplication)
  {
    MarkDirty();

    if (m_uiDebugSendLogs < 5)
    {
      ++m_uiDebugSendLogs;
      plLog::Dev("PL Net: Props '{}' (NetID {}) marked dirty for replication.", GetOwner()->GetName(), GetNetID());
    }
  }
}

plNetworkReplicationProfileDescriptor plNetworkedPropertiesComponent::GetSettings(plUInt32 uiEntry) const
{
  plNetworkReplicationProfileDescriptor settings;
  settings.m_fSendRate = m_fSendRate;
  settings.m_Condition = m_Properties[uiEntry].m_Condition;
  settings.m_Target = m_Properties[uiEntry].m_Target;
  settings.m_Encoding = m_Properties[uiEntry].m_Encoding;
  settings.m_uiPriority = m_Properties[uiEntry].m_uiPriority;

  if (m_ResolvedEntries[uiEntry].m_bHasProfile)
  {
    settings = m_ResolvedEntries[uiEntry].m_Profile;
    settings.m_fSendRate = plMath::Min(settings.m_fSendRate, m_fSendRate);
  }
  return settings;
}

plUInt32 plNetworkedPropertiesComponent::GetOwnerClientID() const
{
  const plNetworkWorldModule* pModule = m_pNetworkModule ? m_pNetworkModule : GetWorld()->GetModule<plNetworkWorldModule>();
  return pModule ? pModule->GetOwnerClientID(this) : 0;
}

void plNetworkedPropertiesComponent::NetworkSerialize(plNetworkMessage& msg)
{
  NetworkSerializeForClient(msg, 0, false);
}

void plNetworkedPropertiesComponent::NetworkSerializeForClient(plNetworkMessage& msg, plUInt32 uiRecipientClientID, bool bInitialSync)
{
  ResolveEntries();

  plDynamicArray<plVariant>& lastSent = m_LastSentValues[uiRecipientClientID];
  plDynamicArray<plTime>& lastSentTimes = m_LastSentTimes[uiRecipientClientID];
  lastSent.SetCount(m_ResolvedEntries.GetCount());
  lastSentTimes.SetCount(m_ResolvedEntries.GetCount());
  const plUInt32 uiOwnerClientID = GetOwnerClientID();
  const plTime now = plNetworkClock::Now();
  plUInt32 uiBitmask = 0;
  struct PendingValue
  {
    plVariant m_Value;
    plUInt32 m_uiIndex;
    plNetSerializeEncoding::Enum m_Encoding;
  };
  plHybridArray<PendingValue, 32> values;

  for (plUInt32 i = 0; i < m_ResolvedEntries.GetCount(); ++i)
  {
    const ResolvedEntry& resolved = m_ResolvedEntries[i];
    const plNetworkReplicationProfileDescriptor settings = GetSettings(i);
    if (!resolved.m_bResolved)
      continue;

    if (settings.m_Condition == plReplicateCondition::InitialOnly && !bInitialSync)
      continue;
    if (!IsSentTo(i, uiRecipientClientID, uiOwnerClientID))
      continue;
    plVariant value = GetReplicatedValue(resolved);
    if (!value.IsValid())
      continue;
    if (!bInitialSync && settings.m_Condition == plReplicateCondition::OnChange && lastSent[i].IsValid() && lastSent[i] == value)
      continue;

    // The world module clears the dirty flag after this call, so a change held back by the send rate must ask Update to
    // mark the component dirty again, or it is never sent.
    // A quarter interval of slack: a send that comes a little early because ticks and frames do not line up still goes out.
    if (!bInitialSync && lastSentTimes[i].GetSeconds() > 0.0 &&
        now - lastSentTimes[i] < plTime::MakeFromSeconds(0.75 / plMath::Max(settings.m_fSendRate, 0.1f)))
    {
      m_bThrottledChangePending = true;
      continue;
    }

    uiBitmask |= PL_BIT(i);
    values.PushBack(PendingValue{std::move(value), i, settings.m_Encoding});
  }

  msg.WriteUInt32(uiBitmask);
  for (const auto& pending : values)
  {
    if (msg.HasWriteError())
      return;
    WriteValue(msg, m_ResolvedEntries[pending.m_uiIndex], pending.m_Value, pending.m_Encoding);
  }

  // Enqueue rejects the entire message on a failed write, including fields that fit before the failure.
  // Leave both caches untouched so a retry sends those values immediately, even on the same tick.
  if (!msg.IsValid() || msg.HasWriteError())
    return;

  for (auto& pending : values)
  {
    lastSent[pending.m_uiIndex] = std::move(pending.m_Value);
    lastSentTimes[pending.m_uiIndex] = now;
  }
}

void plNetworkedPropertiesComponent::NetworkRelayForClient(plNetworkMessage& in_received, plNetworkMessage& out_msg, plUInt32 uiRecipientClientID)
{
  ResolveEntries();

  const plUInt32 uiReceivedMask = in_received.ReadUInt32();
  const plUInt32 uiOwnerClientID = GetOwnerClientID();

  plHybridArray<plVariant, 32> values;
  plUInt32 uiRelayMask = 0;
  for (plUInt32 i = 0; i < m_ResolvedEntries.GetCount() && !in_received.HasReadError(); ++i)
  {
    if ((uiReceivedMask & PL_BIT(i)) == 0)
      continue;

    if (!m_ResolvedEntries[i].m_bResolved)
      break; // Without the configured encoding there is no way to locate the next value.
    const plVariant value = ReadValue(in_received, m_ResolvedEntries[i], GetSettings(i).m_Encoding);
    if (in_received.HasReadError() || !value.IsValid())
      break;
    if (!IsSentTo(i, uiRecipientClientID, uiOwnerClientID))
      continue;

    uiRelayMask |= PL_BIT(i);
    values.PushBack(value);
  }

  out_msg.WriteUInt32(uiRelayMask);
  plUInt32 uiValue = 0;
  for (plUInt32 i = 0; i < m_ResolvedEntries.GetCount(); ++i)
  {
    if ((uiRelayMask & PL_BIT(i)) != 0)
      WriteValue(out_msg, m_ResolvedEntries[i], values[uiValue++], GetSettings(i).m_Encoding);
  }
}

void plNetworkedPropertiesComponent::NetworkDeserialize(plNetworkMessage& msg)
{
  ResolveEntries();
  const plUInt32 uiBitmask = msg.ReadUInt32();

  if (m_uiDebugRecvLogs < 5)
  {
    ++m_uiDebugRecvLogs;
    plLog::Dev("PL Net: Props '{}' (NetID {}) received replication (mask {}).", GetOwner()->GetName(), GetNetID(), uiBitmask);
  }
  for (plUInt32 i = 0; i < m_ResolvedEntries.GetCount(); ++i)
  {
    if ((uiBitmask & PL_BIT(i)) == 0)
      continue;

    ResolvedEntry& resolved = m_ResolvedEntries[i];
    if (!resolved.m_bResolved)
    {
      plLog::Warning("PL Net: Cannot consume unresolved replicated property at index {}.", i);
      return;
    }

    const plNetworkReplicationProfileDescriptor settings = GetSettings(i);
    const plVariant value = ReadValue(msg, resolved, settings.m_Encoding);
    if (msg.HasReadError() || !value.IsValid())
      return;

    // blend interpolatable values in over time on passive peers; snap everything else
    if (m_fInterpolationTime > 0.0f && IsInterpolatableType(value.GetType()) &&
        m_pNetworkModule != nullptr && !m_pNetworkModule->HasLocalAuthority(this))
    {
      const plVariant current = GetCurrentValue(resolved);
      if (current.IsValid() && current.GetType() == value.GetType())
      {
        resolved.m_InterpStart = current;
        resolved.m_InterpTarget = value;
        resolved.m_InterpStartTime = plNetworkClock::Now();
        resolved.m_bInterpolating = true;
        resolved.m_LastObserved = value;
        continue;
      }
    }

    resolved.m_bInterpolating = false;
    ApplyValue(resolved, value);
    resolved.m_LastObserved = value;
  }
}

bool plNetworkedPropertiesComponent::IsInterpolatableType(plVariantType::Enum type)
{
  switch (type)
  {
    case plVariantType::Float:
    case plVariantType::Double:
    case plVariantType::Vector2:
    case plVariantType::Vector3:
    case plVariantType::Vector4:
    case plVariantType::Quaternion:
      return true;
    default:
      return false;
  }
}

plVariant plNetworkedPropertiesComponent::LerpVariant(const plVariant& a, const plVariant& b, float fT)
{
  switch (b.GetType())
  {
    case plVariantType::Float:
      return plMath::Lerp(a.Get<float>(), b.Get<float>(), fT);
    case plVariantType::Double:
      return plMath::Lerp(a.Get<double>(), b.Get<double>(), static_cast<double>(fT));
    case plVariantType::Vector2:
      return plMath::Lerp(a.Get<plVec2>(), b.Get<plVec2>(), fT);
    case plVariantType::Vector3:
      return plMath::Lerp(a.Get<plVec3>(), b.Get<plVec3>(), fT);
    case plVariantType::Vector4:
      return plMath::Lerp(a.Get<plVec4>(), b.Get<plVec4>(), fT);
    case plVariantType::Quaternion:
      return plQuat::MakeSlerp(a.Get<plQuat>(), b.Get<plQuat>(), fT);
    default:
      return b;
  }
}

void plNetworkedPropertiesComponent::TickInterpolation()
{
  const plTime now = plNetworkClock::Now();
  const double fDuration = plMath::Max(0.001, static_cast<double>(m_fInterpolationTime));

  for (ResolvedEntry& resolved : m_ResolvedEntries)
  {
    if (!resolved.m_bInterpolating)
      continue;

    const double fT = plMath::Clamp((now - resolved.m_InterpStartTime).GetSeconds() / fDuration, 0.0, 1.0);
    ApplyValue(resolved, LerpVariant(resolved.m_InterpStart, resolved.m_InterpTarget, static_cast<float>(fT)));

    if (fT >= 1.0)
      resolved.m_bInterpolating = false;
  }
}

bool plNetworkedPropertiesComponent::ReplicatesOwnerTransform() const
{
  for (const ResolvedEntry& resolved : m_ResolvedEntries)
  {
    if (resolved.m_bResolved && resolved.m_Kind == ResolvedEntry::Kind::Member && resolved.m_hComponent.IsInvalidated())
      return true;
  }
  return false;
}

void plNetworkedPropertiesComponent::TakeOverRemotePhysics()
{
  m_bRemotePhysicsTakenOver = true;

  for (plComponent* pComponent : GetOwner()->GetComponents())
  {
    // resolve by type name to avoid a hard dependency on the Jolt plugin
    bool bIsDynamicActor = false;
    for (const plRTTI* pRtti = pComponent->GetDynamicRTTI(); pRtti != nullptr; pRtti = pRtti->GetParentType())
    {
      if (pRtti->GetTypeName() == "plJoltDynamicActorComponent")
      {
        bIsDynamicActor = true;
        break;
      }
    }

    if (!bIsDynamicActor)
      continue;

    const plAbstractProperty* pProperty = pComponent->GetDynamicRTTI()->FindPropertyByName("Kinematic");
    if (pProperty == nullptr || pProperty->GetCategory() != plPropertyCategory::Member)
      continue;

    const auto* pMember = static_cast<const plAbstractMemberProperty*>(pProperty);
    if (plReflectionUtils::GetMemberPropertyValue(pMember, pComponent).ConvertTo<bool>())
      continue; // already kinematic; nothing to take over or restore

    plReflectionUtils::SetMemberPropertyValue(pMember, pComponent, plVariant(true));
    m_TakenOverActors.PushBack(pComponent->GetHandle());
    plLog::Dev("PL Net: '{}' switched to kinematic on non-authoritative peer.", GetOwner()->GetName());
  }
}

void plNetworkedPropertiesComponent::RestoreRemotePhysics()
{
  for (const plComponentHandle& hActor : m_TakenOverActors)
  {
    plComponent* pComponent = nullptr;
    if (!GetWorld()->TryGetComponent(hActor, pComponent))
      continue;

    const plAbstractProperty* pProperty = pComponent->GetDynamicRTTI()->FindPropertyByName("Kinematic");
    if (pProperty != nullptr && pProperty->GetCategory() == plPropertyCategory::Member)
      plReflectionUtils::SetMemberPropertyValue(static_cast<const plAbstractMemberProperty*>(pProperty), pComponent, plVariant(false));
  }

  m_TakenOverActors.Clear();
  m_bRemotePhysicsTakenOver = false;
}

void plNetworkedPropertiesComponent::OnNetworkStateChanged(plNetworkConnectionState::Enum state)
{
  plNetworkComponent::OnNetworkStateChanged(state);

  if (state == plNetworkConnectionState::Disconnected || state == plNetworkConnectionState::Offline)
  {
    RestoreRemotePhysics();
    m_LastSentValues.Clear();
    m_LastSentTimes.Clear();
  }
}

void plNetworkedPropertiesComponent::OnClientDisconnected(plNetworkClient* pClient)
{
  plNetworkComponent::OnClientDisconnected(pClient);

  // Client IDs are not reused, so what was sent to one that left is never compared against again.
  m_LastSentValues.Remove(pClient->m_uiClientID);
  m_LastSentTimes.Remove(pClient->m_uiClientID);
}

PL_STATICLINK_FILE(NetworkPlugin, NetworkPlugin_Components_Implementation_NetworkedPropertiesComponent);
