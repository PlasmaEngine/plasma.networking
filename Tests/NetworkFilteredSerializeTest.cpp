#include "NetworkTestPCH.h"

#include <Core/World/World.h>
#include <NetworkPlugin/Components/NetworkComponent.h>
#include <NetworkPlugin/Core/NetworkMessage.h>
#include <NetworkPlugin/Core/NetworkSerialize.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

class plNetworkFilteredComponent;
using plNetworkFilteredComponentManager = plComponentManager<plNetworkFilteredComponent>;

/// \brief A component that uses the default reflected serialization with a replication target and a condition.
class plNetworkFilteredComponent : public plNetworkComponent
{
  PL_DECLARE_COMPONENT_TYPE(plNetworkFilteredComponent, plNetworkComponent, plNetworkFilteredComponentManager);

public:
  plInt32 m_iShared = 0;
  plInt32 m_iSecret = 0;
  plInt32 m_iSeed = 0;
};

// clang-format off
PL_BEGIN_COMPONENT_TYPE(plNetworkFilteredComponent, 1, plComponentMode::Dynamic)
{
  PL_BEGIN_PROPERTIES
  {
    PL_NET_PROPERTY("Shared", m_iShared),
    PL_NET_PROPERTY_OWNER_ONLY("Secret", m_iSecret),
    PL_NET_PROPERTY_INITIAL_ONLY("Seed", m_iSeed),
  }
  PL_END_PROPERTIES;
}
PL_END_COMPONENT_TYPE
// clang-format on

namespace
{
  constexpr plUInt32 s_uiOwner = 7;
  constexpr plUInt32 s_uiOther = 5;

  struct FilteredPair
  {
    plWorldDesc m_Desc{"FilteredSerialize"};
    plWorld m_World{m_Desc};
    plNetworkFilteredComponent* m_pSource = nullptr;
    plNetworkFilteredComponent* m_pTarget = nullptr;

    FilteredPair()
    {
      PL_LOCK(m_World.GetWriteMarker());
      plGameObjectDesc objectDesc;
      objectDesc.m_bDynamic = true;
      plGameObject* pSource = nullptr;
      plGameObject* pTarget = nullptr;
      m_World.CreateObject(objectDesc, pSource);
      m_World.CreateObject(objectDesc, pTarget);
      m_pSource = AddComponent<plNetworkFilteredComponent>(m_World, pSource);
      m_pTarget = AddComponent<plNetworkFilteredComponent>(m_World, pTarget);
      m_pSource->m_iShared = 11;
      m_pSource->m_iSecret = 22;
      m_pSource->m_iSeed = 33;
    }
  };

  /// Serializes pSource for the context and deserializes the result into pTarget, as a receiver would.
  void Transfer(FilteredPair& ref_pair, const plNetworkSerializeContext& ctx)
  {
    plUInt8 buffer[256] = {};
    plNetworkMessage writer(buffer, 0, PL_ARRAY_SIZE(buffer), 0, 0);
    plNetworkSerializer::SerializePropertiesWithContext(ref_pair.m_pSource, writer, ctx);

    plNetworkMessage reader(buffer, 0, PL_ARRAY_SIZE(buffer), writer.m_uiLength, 0);
    plNetworkSerializer::DeserializePropertiesWithContext(ref_pair.m_pTarget, reader);
    PL_TEST_BOOL(!reader.HasReadError());
    PL_TEST_INT(reader.m_uiPosition, writer.m_uiLength);
  }
} // namespace

PL_CREATE_SIMPLE_TEST(Network, FilteredSerialization)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Type reports its filtering")
  {
    PL_TEST_BOOL(plNetworkSerializer::HasFilteredProperties(plGetStaticRTTI<plNetworkFilteredComponent>()));
    PL_TEST_BOOL(plNetworkSerializer::HasPerRecipientProperties(plGetStaticRTTI<plNetworkFilteredComponent>()));
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Owner-only values reach only the owner")
  {
    FilteredPair pair;
    PL_LOCK(pair.m_World.GetWriteMarker());

    plNetworkSerializeContext ctx;
    ctx.m_uiOwnerClientID = s_uiOwner;
    ctx.m_uiRecipientClientID = s_uiOther;
    Transfer(pair, ctx);
    PL_TEST_INT(pair.m_pTarget->m_iShared, 11);
    PL_TEST_INT(pair.m_pTarget->m_iSecret, 0);
    PL_TEST_INT(pair.m_pTarget->m_iSeed, 0);

    ctx.m_uiRecipientClientID = s_uiOwner;
    Transfer(pair, ctx);
    PL_TEST_INT(pair.m_pTarget->m_iSecret, 22);
    PL_TEST_INT(pair.m_pTarget->m_iSeed, 0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Initial sync carries initial-only values")
  {
    FilteredPair pair;
    PL_LOCK(pair.m_World.GetWriteMarker());

    plNetworkSerializeContext ctx;
    ctx.m_bIsInitialSync = true;
    ctx.m_uiOwnerClientID = s_uiOwner;
    ctx.m_uiRecipientClientID = s_uiOther;
    Transfer(pair, ctx);
    PL_TEST_INT(pair.m_pTarget->m_iShared, 11);
    PL_TEST_INT(pair.m_pTarget->m_iSecret, 0);
    PL_TEST_INT(pair.m_pTarget->m_iSeed, 33);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The server relays an owner's upload without its owner-only values")
  {
    FilteredPair pair;
    PL_LOCK(pair.m_World.GetWriteMarker());

    // The owner's upload to the server (recipient 0) carries everything.
    plUInt8 upload[256] = {};
    plNetworkMessage writer(upload, 0, PL_ARRAY_SIZE(upload), 0, 0);
    plNetworkSerializeContext uploadCtx;
    uploadCtx.m_uiOwnerClientID = s_uiOwner;
    plNetworkSerializer::SerializePropertiesWithContext(pair.m_pSource, writer, uploadCtx);

    plUInt8 relayed[256] = {};
    plNetworkMessage received(upload, 0, PL_ARRAY_SIZE(upload), writer.m_uiLength, 0);
    plNetworkMessage relay(relayed, 0, PL_ARRAY_SIZE(relayed), 0, 0);
    plNetworkSerializeContext relayCtx;
    relayCtx.m_uiOwnerClientID = s_uiOwner;
    relayCtx.m_uiRecipientClientID = s_uiOther;
    plNetworkSerializer::RelayPropertiesWithContext(plGetStaticRTTI<plNetworkFilteredComponent>(), received, relay, relayCtx);
    PL_TEST_BOOL(!received.HasReadError());

    plNetworkMessage reader(relayed, 0, PL_ARRAY_SIZE(relayed), relay.m_uiLength, 0);
    plNetworkSerializer::DeserializePropertiesWithContext(pair.m_pTarget, reader);
    PL_TEST_BOOL(!reader.HasReadError());
    PL_TEST_INT(pair.m_pTarget->m_iShared, 11);
    PL_TEST_INT(pair.m_pTarget->m_iSecret, 0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The component's default serialization filters per recipient")
  {
    FilteredPair pair;
    PL_LOCK(pair.m_World.GetWriteMarker());

    PL_TEST_BOOL(pair.m_pSource->RequiresPerRecipientSerialization());

    // Without a network module nobody owns the object, so the server (client 0) is the owner.
    plUInt8 buffer[256] = {};
    plNetworkMessage writer(buffer, 0, PL_ARRAY_SIZE(buffer), 0, 0);
    pair.m_pSource->NetworkSerializeForClient(writer, s_uiOther, true);

    plNetworkMessage reader(buffer, 0, PL_ARRAY_SIZE(buffer), writer.m_uiLength, 0);
    pair.m_pTarget->NetworkDeserialize(reader);
    PL_TEST_BOOL(!reader.HasReadError());
    PL_TEST_INT(pair.m_pTarget->m_iShared, 11);
    PL_TEST_INT(pair.m_pTarget->m_iSecret, 0);
    PL_TEST_INT(pair.m_pTarget->m_iSeed, 33);
  }
}
