#include <NetworkPlugin/NetworkPluginPCH.h>

#include <Foundation/Configuration/CVar.h>
#include <Foundation/Threading/Lock.h>
#include <Foundation/Threading/Mutex.h>
#include <NetworkPlugin/Core/Driver/DriverRegistry.h>
#include <NetworkPlugin/Core/Driver/platform/DriverPlatform.h>

#if BUILDSYSTEM_ENABLE_ENET_SUPPORT
#  include <NetworkPlugin/Core/Driver/enet/DriverEnet.h>
#endif

plCVarString cvar_NetworkingDriver("Networking.Driver", "", plCVarFlags::Default, "Network driver every new peer uses, by registered name (ENet, Platform or a plugin's driver). Empty uses the peer's config.");

namespace
{
  struct DriverEntry
  {
    plString m_sName;
    plNetworkDriverRegistry::CreateFunc m_CreateFunc;
    bool m_bBuiltIn = false;
  };

  plMutex s_DriversMutex;
  plDynamicArray<DriverEntry> s_Drivers;

  /// The plugin's startup adds the built-in drivers; first use adds them too, so the registry also works before it.
  plDynamicArray<DriverEntry>& GetDrivers()
  {
    if (s_Drivers.IsEmpty())
    {
      // Room for plugin drivers, so registering one later doesn't move the array.
      s_Drivers.Reserve(16);

#if BUILDSYSTEM_ENABLE_ENET_SUPPORT
      DriverEntry& enet = s_Drivers.ExpandAndGetRef();
      enet.m_sName = "ENet";
      enet.m_CreateFunc = []() -> plNetworkDriverInterface* { return PL_DEFAULT_NEW(plDriverEnet); };
      enet.m_bBuiltIn = true;
#endif

      DriverEntry& platform = s_Drivers.ExpandAndGetRef();
      platform.m_sName = "Platform";
      platform.m_CreateFunc = []() -> plNetworkDriverInterface* { return PL_DEFAULT_NEW(plDriverPlatform); };
      platform.m_bBuiltIn = true;
    }

    return s_Drivers;
  }

  DriverEntry* FindDriver(plStringView sName)
  {
    for (DriverEntry& entry : GetDrivers())
    {
      if (entry.m_sName.IsEqual_NoCase(sName))
        return &entry;
    }

    return nullptr;
  }
} // namespace

void plNetworkDriverRegistry_Startup()
{
  PL_LOCK(s_DriversMutex);
  GetDrivers();
}

void plNetworkDriverRegistry_Shutdown()
{
  PL_LOCK(s_DriversMutex);
  s_Drivers.Clear();
  s_Drivers.Compact();
}

plResult plNetworkDriverRegistry::RegisterDriver(plStringView sName, CreateFunc createFunc)
{
  if (sName.IsEmpty() || !createFunc.IsValid())
  {
    plLog::Error("PL Net: A network driver needs a name and a create function.");
    return PL_FAILURE;
  }

  PL_LOCK(s_DriversMutex);

  if (const DriverEntry* pExisting = FindDriver(sName))
  {
    plLog::Error("PL Net: Network driver '{}' is already registered.", pExisting->m_sName);
    return PL_FAILURE;
  }

  DriverEntry& entry = GetDrivers().ExpandAndGetRef();
  entry.m_sName = sName;
  entry.m_CreateFunc = createFunc;
  plLog::Dev("PL Net: Registered network driver '{}'.", sName);
  return PL_SUCCESS;
}

void plNetworkDriverRegistry::UnregisterDriver(plStringView sName)
{
  PL_LOCK(s_DriversMutex);

  plDynamicArray<DriverEntry>& drivers = GetDrivers();
  for (plUInt32 i = 0; i < drivers.GetCount(); ++i)
  {
    if (!drivers[i].m_sName.IsEqual_NoCase(sName))
      continue;

    if (drivers[i].m_bBuiltIn)
    {
      plLog::Warning("PL Net: The built-in network driver '{}' can't be unregistered.", drivers[i].m_sName);
      return;
    }

    drivers.RemoveAtAndCopy(i);
    return;
  }
}

bool plNetworkDriverRegistry::IsDriverRegistered(plStringView sName)
{
  PL_LOCK(s_DriversMutex);
  return FindDriver(sName) != nullptr;
}

plString plNetworkDriverRegistry::GetRegisteredName(plStringView sName)
{
  PL_LOCK(s_DriversMutex);
  const DriverEntry* pEntry = FindDriver(sName);
  return pEntry ? pEntry->m_sName : plString();
}

void plNetworkDriverRegistry::GetDriverNames(plDynamicArray<plString>& out_names)
{
  PL_LOCK(s_DriversMutex);

  out_names.Clear();
  for (const DriverEntry& entry : GetDrivers())
  {
    out_names.PushBack(entry.m_sName);
  }
}

plNetworkDriverInterface* plNetworkDriverRegistry::CreateDriver(plStringView sName)
{
  CreateFunc createFunc;
  {
    PL_LOCK(s_DriversMutex);
    const DriverEntry* pEntry = FindDriver(sName);
    if (pEntry == nullptr)
      return nullptr;

    createFunc = pEntry->m_CreateFunc;
  }

  // Called outside the lock, so a driver's constructor may use the registry.
  return createFunc();
}

plString plNetworkDriverRegistry::GetDriverOverride()
{
  return plStringView(cvar_NetworkingDriver.GetValue());
}
