#include "NetworkPluginPCH.h"

#include <Foundation/Configuration/Startup.h>
#include <Core/ResourceManager/ResourceManager.h>
#include <NetworkPlugin/Core/NetworkReplicationProfileResource.h>

// DriverRegistry.cpp: the built-in drivers' entries, made here so they are not allocated by whoever asks first.
void plNetworkDriverRegistry_Startup();
void plNetworkDriverRegistry_Shutdown();


// clang-format off
PL_BEGIN_SUBSYSTEM_DECLARATION(Network, NetworkPluginStartup)

  // list all the subsystems that we want to be initialized first
  BEGIN_SUBSYSTEM_DEPENDENCIES
    "Foundation", // all subsystems from the 'Foundation' group (this is redundant, because `Core` already depends on `Foundation`)
    "Core"        // and all subsystems from the 'Core' group
  END_SUBSYSTEM_DEPENDENCIES

  ON_CORESYSTEMS_STARTUP
  {
    plResourceManager::RegisterResourceForAssetType("NetworkReplicationProfile", plGetStaticRTTI<plNetworkReplicationProfileResource>());
    const plNetworkReplicationProfileResourceHandle hFallback = plResourceManager::CreateResource<plNetworkReplicationProfileResource>(
      "NetworkReplicationProfileFallback", plNetworkReplicationProfileDescriptor(), "Default network replication profile");
    plResourceManager::SetResourceTypeMissingFallback<plNetworkReplicationProfileResource>(hFallback);
    plNetworkDriverRegistry_Startup();
  }

  ON_CORESYSTEMS_SHUTDOWN
  {
    plNetworkDriverRegistry_Shutdown();
    plResourceManager::SetResourceTypeMissingFallback<plNetworkReplicationProfileResource>(plNetworkReplicationProfileResourceHandle());
    plNetworkReplicationProfileResource::CleanupDynamicPluginReferences();
  }

  ON_HIGHLEVELSYSTEMS_STARTUP
  {
  }

  ON_HIGHLEVELSYSTEMS_SHUTDOWN
  {
  }

PL_END_SUBSYSTEM_DECLARATION;
