using UnrealBuildTool;

public class ScytheComponents : ModuleRules
{
    public ScytheComponents(ReadOnlyTargetRules Target) : base(Target)
    {
        bUsePrecompiled=true;
        
        PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "PhysicsCore",
                "InteractiveToolsFramework",
                "MeshDescription",
                "StaticMeshDescription",
                "GeometryCore",
                "GeometryFramework",
                "GeometryAlgorithms",
                "DynamicMesh",
                "MeshConversion",
                "ModelingOperators",
                "DeveloperSettings",
                "InputCore",
                "UnrealEd",
                // "ScytheSettings",
                // "ScytheCommon"
            }
        );

        PrivateDependencyModuleNames.AddRange(
            new string[]
            {
                "CoreUObject",
                "Engine",
                "ModelingComponents",
                "DynamicMesh",
                "RenderCore",
                "ModelingComponentsEditorOnly", // used for converting volume to mesh
                // "ScytheDataAssets",
                "ScytheSettings",
                "ScytheCommon", // hotspot delegate
                "EditorSubsystem",
                "Slate",
                "SlateCore",
            }
        );
    }
}

