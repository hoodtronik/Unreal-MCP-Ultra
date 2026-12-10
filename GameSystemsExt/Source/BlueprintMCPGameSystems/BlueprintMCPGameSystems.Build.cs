using UnrealBuildTool;

// CLAUDE-NOTE (2026-12-10): StateTree and MVVM ship as a SEPARATE opt-in sibling plugin, like PoseSearchExt and
// RiotCrowd: one module cannot link a plugin optionally, and the core plugin must load in projects that have neither
// switched on. Behavior trees, tags, effects and input need no such plugin and are in the core.
public class BlueprintMCPGameSystems : ModuleRules
{
	public BlueprintMCPGameSystems(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "Json", "JsonUtilities" });
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"UnrealEd",
			"AssetRegistry",
			"AssetTools",
			"EditorScriptingUtilities",
			"EditorSubsystem",
			"GameplayTags",
			"Kismet",
			"BlueprintGraph",
			"UMG",
			"UMGEditor",
			"BlueprintMCP",
			"StateTreeModule",
			"StateTreeEditorModule",
			"PropertyBindingUtils",
			"FieldNotification",
			"ModelViewViewModel",
			"ModelViewViewModelBlueprint",
			"ModelViewViewModelEditor",
		});
	}
}
