#include "NetworkTestPCH.h"

#include "NetworkTestHarness.h"

// clang-format off
PL_BEGIN_COMPONENT_TYPE(plNetworkRpcProbeComponent, 1, plComponentMode::Dynamic)
{
  PL_BEGIN_FUNCTIONS
  {
    PL_FUNCTION_PROPERTY(RpcServer)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::Server)),
    PL_FUNCTION_PROPERTY(RpcOwner)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::Owner)),
    PL_FUNCTION_PROPERTY(RpcAllClients)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::AllClients)),
    PL_FUNCTION_PROPERTY(RpcAll)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::AllClientsAndServer)),
    PL_FUNCTION_PROPERTY(RpcMulticast)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::Multicast)),
  }
  PL_END_FUNCTIONS;
}
PL_END_COMPONENT_TYPE

PL_BEGIN_COMPONENT_TYPE(plNetworkRpcTwinComponent, 1, plComponentMode::Dynamic)
{
  PL_BEGIN_FUNCTIONS
  {
    PL_FUNCTION_PROPERTY(RpcServer)->AddAttributes(new plNetworkRpcAttribute(plNetworkRpcTarget::Server)),
  }
  PL_END_FUNCTIONS;
}
PL_END_COMPONENT_TYPE

PL_BEGIN_COMPONENT_TYPE(plNetworkCounterComponent, 1, plComponentMode::Dynamic)
PL_END_COMPONENT_TYPE

PL_BEGIN_COMPONENT_TYPE(plNetworkMessageProbeComponent, 1, plComponentMode::Dynamic)
{
  PL_BEGIN_MESSAGEHANDLERS
  {
    PL_MESSAGE_HANDLER(plMsgNetworkScriptMessage, OnScriptMessage),
    PL_MESSAGE_HANDLER(plMsgNetworkPlayerJoined, OnPlayerJoined),
    PL_MESSAGE_HANDLER(plMsgNetworkPlayerLeft, OnPlayerLeft),
    PL_MESSAGE_HANDLER(plMsgNetworkAllPlayersReady, OnAllPlayersReady),
  }
  PL_END_MESSAGEHANDLERS;
}
PL_END_COMPONENT_TYPE
// clang-format on

void plNetworkMessageProbeComponent::OnScriptMessage(plMsgNetworkScriptMessage& ref_msg)
{
  m_Messages.PushBack(ref_msg);

  if (m_bEcho)
    GetWorld()->GetModule<plNetworkWorldModule>()->GetSession()->SendScriptMessageToServer(ref_msg.m_sName, ref_msg.m_Value);
}
