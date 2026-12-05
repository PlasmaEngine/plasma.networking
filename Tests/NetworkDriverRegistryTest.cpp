#include "NetworkTestPCH.h"

#include <Foundation/Configuration/CVar.h>
#include <Foundation/Threading/AtomicInteger.h>
#include <NetworkPlugin/Core/Driver/DriverRegistry.h>
#include <NetworkPlugin/Core/Driver/enet/DriverEnet.h>
#include <NetworkPlugin/Core/NetworkPeer.h>
#include <TestFramework/Utilities/TestLogInterface.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

namespace
{
  plAtomicInteger32 s_iCustomDriversCreated;

  /// A user driver: ENet underneath, under its own name, so it can carry a real session.
  class plNetworkTestCustomDriver : public plDriverEnet
  {
  public:
    plStringView GetDriverName() const override { return "TestCustom"; }
    plString GetLocalSessionAddress() const override { return "custom:session"; }
  };

  plNetworkDriverInterface* CreateCustomDriver()
  {
    s_iCustomDriversCreated.Increment();
    return PL_DEFAULT_NEW(plNetworkTestCustomDriver);
  }

  /// Registers the custom driver for one test block and removes it again.
  struct CustomDriverScope
  {
    CustomDriverScope() { m_bRegistered = plNetworkDriverRegistry::RegisterDriver("TestCustom", &CreateCustomDriver).Succeeded(); }
    ~CustomDriverScope() { plNetworkDriverRegistry::UnregisterDriver("TestCustom"); }
    bool m_bRegistered = false;
  };

  /// Sets the Networking.Driver CVar for one test block.
  struct DriverOverrideScope
  {
    explicit DriverOverrideScope(plStringView sDriver)
    {
      m_pCVar = static_cast<plCVarString*>(plCVar::FindCVarByName("Networking.Driver"));
      if (m_pCVar)
        *m_pCVar = sDriver;
    }

    ~DriverOverrideScope()
    {
      if (m_pCVar)
        *m_pCVar = "";
    }

    plCVarString* m_pCVar = nullptr;
  };
} // namespace

PL_CREATE_SIMPLE_TEST(Network, DriverRegistry)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Built-in drivers")
  {
    PL_TEST_BOOL(plNetworkDriverRegistry::IsDriverRegistered("ENet"));
    PL_TEST_BOOL(plNetworkDriverRegistry::IsDriverRegistered("Platform"));
    PL_TEST_STRING(plNetworkDriverRegistry::GetRegisteredName("enet"), "ENet");
    PL_TEST_BOOL(plNetworkDriverRegistry::GetRegisteredName("NoSuchDriver").IsEmpty());

    plDynamicArray<plString> names;
    plNetworkDriverRegistry::GetDriverNames(names);
    PL_TEST_BOOL(names.GetCount() >= 2);
    PL_TEST_STRING(names[0], "ENet");
    PL_TEST_STRING(names[1], "Platform");

    plNetworkConfig config;
    PL_TEST_STRING(config.GetDriverName(), "ENet");
    config.m_DriverType = plDriverTypeEnum::Platform;
    PL_TEST_STRING(config.GetDriverName(), "Platform");
    config.m_sDriver = "TestCustom";
    PL_TEST_STRING(config.GetDriverName(), "TestCustom");
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Register and unregister")
  {
    plTestLogInterface log;
    plTestLogSystemScope logScope(&log);
    log.ExpectMessage("is already registered", plLogMsgType::ErrorMsg, 2);
    log.ExpectMessage("needs a name and a create function", plLogMsgType::ErrorMsg, 1);
    log.ExpectMessage("can't be unregistered", plLogMsgType::WarningMsg, 1);

    {
      CustomDriverScope custom;
      PL_TEST_BOOL(custom.m_bRegistered);
      PL_TEST_BOOL(plNetworkDriverRegistry::IsDriverRegistered("testcustom"));

      // Neither a built-in nor another plugin's name can be taken.
      PL_TEST_BOOL(plNetworkDriverRegistry::RegisterDriver("enet", &CreateCustomDriver).Failed());
      PL_TEST_BOOL(plNetworkDriverRegistry::RegisterDriver("TESTCUSTOM", &CreateCustomDriver).Failed());
      PL_TEST_BOOL(plNetworkDriverRegistry::RegisterDriver("", &CreateCustomDriver).Failed());

      const plInt32 iCreatedBefore = s_iCustomDriversCreated;
      plNetworkDriverInterface* pDriver = plNetworkDriverRegistry::CreateDriver("TestCustom");
      if (PL_TEST_BOOL(pDriver != nullptr))
      {
        PL_TEST_STRING(pDriver->GetDriverName(), "TestCustom");
        PL_DEFAULT_DELETE(pDriver);
      }
      PL_TEST_INT(s_iCustomDriversCreated, iCreatedBefore + 1);

      // The built-in drivers stay whatever is asked.
      plNetworkDriverRegistry::UnregisterDriver("ENet");
      PL_TEST_BOOL(plNetworkDriverRegistry::IsDriverRegistered("ENet"));
    }

    PL_TEST_BOOL(!plNetworkDriverRegistry::IsDriverRegistered("TestCustom"));
    PL_TEST_BOOL(plNetworkDriverRegistry::CreateDriver("TestCustom") == nullptr);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A session runs on a custom driver")
  {
    CustomDriverScope custom;
    if (!PL_TEST_BOOL(custom.m_bRegistered))
      return;

    NetworkEndpoint host, client;
    host.m_sDriver = "TestCustom";
    client.m_sDriver = "testcustom";
    if (!PL_TEST_BOOL(host.Start(true)) || !PL_TEST_BOOL(client.Start(false, host.GetPort())))
      return;

    const Pumped all({&host, &client});
    PL_TEST_BOOL(PumpAll(all, [&] { return client.m_pModule->IsConnected(); }));

    PL_TEST_STRING(host.m_pModule->GetPeer()->GetTransportDriver()->GetDriverName(), "TestCustom");
    PL_TEST_STRING(client.m_pModule->GetPeer()->GetTransportDriver()->GetDriverName(), "TestCustom");

    // The peer records the registered spelling, which a lobby advertises with the driver's own address.
    PL_TEST_STRING(client.m_pModule->GetPeer()->m_Config.m_sDriver, "TestCustom");
    PL_TEST_STRING(host.m_pModule->GetPeer()->GetDriver()->GetLocalSessionAddress(), "custom:session");

    client.Stop();
    host.Stop();
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Networking.Driver overrides the config")
  {
    CustomDriverScope custom;
    DriverOverrideScope driverOverride("TestCustom");
    if (!PL_TEST_BOOL(custom.m_bRegistered && driverOverride.m_pCVar != nullptr))
      return;

    NetworkEndpoint host;
    host.m_sDriver = "ENet";
    if (!PL_TEST_BOOL(host.Start(true)))
      return;

    PL_TEST_STRING(host.m_pModule->GetPeer()->GetTransportDriver()->GetDriverName(), "TestCustom");
    host.Stop();
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "An unknown driver falls back to ENet")
  {
    plTestLogInterface log;
    plTestLogSystemScope logScope(&log);
    log.ExpectMessage("is not registered, falling back to the ENet driver", plLogMsgType::WarningMsg, 1);

    NetworkEndpoint host;
    host.m_sDriver = "NoSuchDriver";
    if (!PL_TEST_BOOL(host.Start(true)))
      return;

    PL_TEST_STRING(host.m_pModule->GetPeer()->GetTransportDriver()->GetDriverName(), "ENet");
    PL_TEST_STRING(host.m_pModule->GetPeer()->m_Config.m_sDriver, "ENet");
    host.Stop();
  }
}
