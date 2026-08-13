// Copyright Shambler Studio, LLC. All Rights Reserved.

using System.IO;
using UnrealBuildTool;

public class Scythe : ModuleRules
{
	public Scythe(ReadOnlyTargetRules Target) : base(Target)
	{
		bUsePrecompiled=true;
		
		PublicIncludePaths.AddRange(
			new string[] {
				// ... add public include paths required here ...
			}
			);
				
		
		PrivateIncludePaths.AddRange(
			new string[] {
				// ... add other private include paths required here ...
			}
			);
			
		
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core", 
				"GeometryCore"
			}
			);
			
		
                PrivateDependencyModuleNames.AddRange(
                        new string[]
                        {
                "CoreUObject",
                "ApplicationCore",
                "AssetRegistry",
                "Slate",
                "SlateCore",
                "AdvancedPreviewScene",
                "Engine",
                "InputCore",
				"EditorFramework",
				"UnrealEd",
                "ContentBrowser",
				"ContentBrowserData",
				"StatusBar",
				"Projects",
				"TypedElementRuntime",
				"InteractiveToolsFramework",
				"LevelEditor",
				"EditorInteractiveToolsFramework",
				"GeometryFramework",
				"GeometryCore",
				"GeometryProcessingInterfaces",
				"DynamicMesh",
				"ModelingComponents",
				"ModelingComponentsEditorOnly",
				"MeshModelingTools",
				"MeshModelingToolsExp",
				"MeshModelingToolsEditorOnly",
				"MeshModelingToolsEditorOnlyExp",
				"MeshLODToolset",
				"ToolWidgets",
				"EditorWidgets",
				"ModelingEditorUI",
				"WidgetRegistration",
				"DeveloperSettings",
				"PropertyEditor",
				"ToolMenus",
				"EditorConfig",
				"ToolPresetAsset",
				"ToolPresetEditor",
				"EditorConfig", 
				"ModelingToolsEditorMode",
				"ScytheTools",
				"ScytheComponents",
				"GeometryScriptingCore", 
				"ModelingOperators",
				"ScytheSettings",
				"ScytheCommon",
				"RenderCore",
				"ScytheMaterialBrowser",
				"UMG",
				"EditorSubsystem"
			}
		);
		
		
		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
				// ... add any modules that your module loads dynamically here ...
			}
		);
		

	}
}

