// #pl-version 1

using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class PlasmaNetworkingWorkspace : WorkspaceRules
{
    public PlasmaNetworkingWorkspace(BuildContext context) : base(context)
    {
        TargetNames.Add("NetworkPlugin");

        // Android builds the runtime plugin only.
        if (context.Platform != TargetPlatform.Android)
        {
            TargetNames.Add("EditorPluginNetworking");
            TargetNames.Add("NetworkTest");
        }
    }
}
