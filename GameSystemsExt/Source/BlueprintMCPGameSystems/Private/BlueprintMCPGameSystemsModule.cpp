// BlueprintMCPGameSystems - optional StateTree and view model (MVVM) endpoints for BlueprintMCP.
// StateTreeText.cpp: StateTrees as text. ViewModels.cpp: view models and bindings of Widget Blueprints.

#include "Modules/ModuleManager.h"
#include "BlueprintMCPServer.h"
#include "GameSystemsShared.h"

class FBlueprintMCPGameSystemsModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// Registration must happen during module load (routes are bound once in FBlueprintMCPServer::Start()).
		// CLAUDE-NOTE: none is marked as a mutation: each write runs its own transaction, after trying it out first.
		auto Add = [](const TCHAR* Route, const TCHAR* Key, TFunction<FString(const FString&)> H)
		{
			FBlueprintMCPServer::FExternalEndpoint E;
			E.Route = Route;
			E.EndpointKey = Key;
			E.Handler = MoveTemp(H);
			E.bIsMutation = false;
			E.bIsPost = true;
			FBlueprintMCPServer::RegisterExternalEndpoint(MoveTemp(E));
		};
		Add(TEXT("/api/state-tree"), TEXT("state-tree"), &BPMCPGameSystems::HandleGetStateTree);
		Add(TEXT("/api/apply-state-tree"), TEXT("apply-state-tree"), &BPMCPGameSystems::HandleApplyStateTree);
		Add(TEXT("/api/state-tree-nodes"), TEXT("state-tree-nodes"), &BPMCPGameSystems::HandleListStateTreeNodes);
		Add(TEXT("/api/view-models"), TEXT("view-models"), &BPMCPGameSystems::HandleViewModels);
	}
};

IMPLEMENT_MODULE(FBlueprintMCPGameSystemsModule, BlueprintMCPGameSystems);
