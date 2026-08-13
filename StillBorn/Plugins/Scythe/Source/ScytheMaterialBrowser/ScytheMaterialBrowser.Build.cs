using UnrealBuildTool;

public class ScytheMaterialBrowser : ModuleRules
{
    public ScytheMaterialBrowser(ReadOnlyTargetRules Target) : base(Target)
    {
        bUsePrecompiled=true;
        
        PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "EditorSubsystem", 
                "ScytheCommon"
            }
        );

        PrivateDependencyModuleNames.AddRange(
            new string[]
            {
                "UnrealEd",
                "CoreUObject",
                "Engine",
                "Slate",
                "SlateCore",
                "InputCore",
                "ScytheSettings",
                "ScytheCommon",
                "RenderCore",
                "RHI",
                "ContentBrowser",
                "ToolWidgets",
                "ToolMenus", 
                "HotspotEditor",
                "AssetTools",
                "AssetRegistry",
                "ScytheDataAssets",
                "Projects",
                "ToolWidgets"
            }
        );
    }
}

