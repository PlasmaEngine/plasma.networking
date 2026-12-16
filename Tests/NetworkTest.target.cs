using System.IO;
using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class NetworkTestTarget : TargetRules
{
    public NetworkTestTarget(BuildContext context) : base(context)
    {
        Type = TargetType.Executable;
        OutputName = "NetworkTest";
        OutputDirectory = Path.Combine(context.ProjectRoot, "Bin", "Tests", $"{context.Platform}_x64_{context.Configuration}");
        UsePCHFiles = true;
        UseUnityBuild = true;
        UseAdaptiveUnityBuild = true;
        GenerateDebugInfo = true;
        TargetDependencies.Add("NetworkPlugin");

        // A desktop console program; an Android build of the package is its runtime plugins alone.
        SupportedPlatforms.Remove(TargetPlatform.Android);
        Enabled = context.Platform != TargetPlatform.Android;
        DisabledReason = "The test program runs on the desktop only; build the runtime targets for Android.";

        ExtraModules.Add("NetworkTestModule");
    }
}
