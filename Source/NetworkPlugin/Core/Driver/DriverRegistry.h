#pragma once

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Strings/String.h>
#include <Foundation/Types/Delegate.h>
#include <NetworkPlugin/NetworkPluginDLL.h>

class plNetworkDriverInterface;

/// \brief The network drivers a peer can be created on, by name.
///
/// "ENet" and "Platform" are always registered. Other plugins add their own drivers here: a driver package, or a game's
/// own plugin. A peer picks its driver by name in this order:
/// 1. The Networking.Driver CVar, when it is not empty. It applies to every new peer, and can be set on the command line
///    (-Networking.Driver MyDriver).
/// 2. plNetworkConfig::m_sDriver, when it is not empty.
/// 3. plNetworkConfig::m_DriverType.
///
/// A name that is not registered falls back to ENet with a warning, as the Platform driver does without a transport.
///
/// Register a driver when its plugin starts (an ON_CORESYSTEMS_STARTUP block) and unregister it when the plugin shuts
/// down. Peers that still run on it must be stopped first: their driver's code lives in that plugin.
///
/// \code
/// class MyDriver : public plNetworkDriverInterface { ... };
///
/// ON_CORESYSTEMS_STARTUP { plNetworkDriverRegistry::RegisterDriver<MyDriver>("MyDriver").IgnoreResult(); }
/// ON_CORESYSTEMS_SHUTDOWN { plNetworkDriverRegistry::UnregisterDriver("MyDriver"); }
/// \endcode
///
/// All functions are thread safe.
class PL_NETWORKPLUGIN_DLL plNetworkDriverRegistry
{
public:
  /// \brief Creates a driver with PL_DEFAULT_NEW. The peer that uses it deletes it with PL_DEFAULT_DELETE.
  using CreateFunc = plDelegate<plNetworkDriverInterface*()>;

  /// \brief Adds a driver under a name, compared without case. Fails when the name is empty or already taken, so a
  /// built-in driver can't be replaced and two plugins can't claim the same name.
  PL_NODISCARD static plResult RegisterDriver(plStringView sName, CreateFunc createFunc);

  /// \brief Adds a driver type that has a default constructor.
  template <typename DriverType>
  PL_NODISCARD static plResult RegisterDriver(plStringView sName)
  {
    return RegisterDriver(sName, []() -> plNetworkDriverInterface* { return PL_DEFAULT_NEW(DriverType); });
  }

  /// \brief Removes a driver that RegisterDriver added. The built-in drivers stay.
  static void UnregisterDriver(plStringView sName);

  /// \brief True when a driver of this name can be created.
  static bool IsDriverRegistered(plStringView sName);

  /// \brief The registered name as it was registered ("enet" -> "ENet"); empty when it is not registered.
  static plString GetRegisteredName(plStringView sName);

  /// \brief The names of every registered driver, the built-in ones first.
  static void GetDriverNames(plDynamicArray<plString>& out_names);

  /// \brief A new driver of this name, or nullptr when it is not registered or its function returns none.
  static plNetworkDriverInterface* CreateDriver(plStringView sName);

  /// \brief The name the Networking.Driver CVar holds; empty when it is not set.
  static plString GetDriverOverride();
};
