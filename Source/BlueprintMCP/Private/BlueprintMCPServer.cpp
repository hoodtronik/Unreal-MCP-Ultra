#include "BlueprintMCPServer.h"
#include "SourceControlHelpers.h"
#include "Materials/MaterialExpression.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node.h"
#include "K2Node_CallFunction.h"
#include "K2Node_Event.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_EditablePinBase.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "K2Node_BreakStruct.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_CallParentFunction.h"
#include "K2Node_IfThenElse.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "HttpServerModule.h"
#include "IHttpRouter.h"
#include "HttpPath.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "UObject/SavePackage.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/OutputDeviceHelper.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "UObject/UObjectIterator.h"
#include "Misc/PackageName.h"
#include "UObject/LinkerLoad.h"
#include "Engine/UserDefinedEnum.h"
#include "Editor.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionClamp.h"
#include "Materials/MaterialExpressionOneMinus.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphSchema.h"

// Animation Blueprint support
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/Skeleton.h"
#include "AnimGraphNode_StateMachine.h"
#include "AnimGraphNode_AssetPlayerBase.h"
#include "AnimGraphNode_SequencePlayer.h"
#include "AnimGraphNode_BlendSpacePlayer.h"
#include "AnimGraphNode_Base.h"
#include "AnimStateNode.h"
#include "AnimStateTransitionNode.h"
#include "AnimStateConduitNode.h"
#include "AnimStateEntryNode.h"
#include "AnimationStateMachineGraph.h"
#include "AnimationGraph.h"
#include "AnimationTransitionGraph.h"

// ============================================================
// Helpers
// ============================================================

FString FBlueprintMCPServer::JsonToString(TSharedRef<FJsonObject> JsonObj)
{
	FString Output;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Output);
	FJsonSerializer::Serialize(JsonObj, Writer);
	return Output;
}

FAssetData* FBlueprintMCPServer::FindAnyAsset(const FString& NameOrPath)
{
	FAssetData* Asset = FindBlueprintAsset(NameOrPath);
	if (!Asset)
		Asset = FindMaterialAsset(NameOrPath);
	if (!Asset)
		Asset = FindMaterialInstanceAsset(NameOrPath);
	if (!Asset)
		Asset = FindMaterialFunctionAsset(NameOrPath);
	return Asset;
}

FAssetData* FBlueprintMCPServer::FindBlueprintAsset(const FString& NameOrPath)
{
	for (FAssetData& Asset : AllBlueprintAssets)
	{
		if (Asset.AssetName.ToString() == NameOrPath || Asset.PackageName.ToString() == NameOrPath)
		{
			return &Asset;
		}
	}
	// Case-insensitive fallback
	for (FAssetData& Asset : AllBlueprintAssets)
	{
		if (Asset.AssetName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase) ||
			Asset.PackageName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase))
		{
			return &Asset;
		}
	}
	return nullptr;
}

FAssetData* FBlueprintMCPServer::FindMapAsset(const FString& NameOrPath)
{
	for (FAssetData& Asset : AllMapAssets)
	{
		if (Asset.AssetName.ToString() == NameOrPath || Asset.PackageName.ToString() == NameOrPath)
		{
			return &Asset;
		}
	}
	// Case-insensitive fallback
	for (FAssetData& Asset : AllMapAssets)
	{
		if (Asset.AssetName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase) ||
			Asset.PackageName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase))
		{
			return &Asset;
		}
	}
	return nullptr;
}

UBlueprint* FBlueprintMCPServer::LoadBlueprintByName(const FString& NameOrPath, FString& OutError)
{
	// Strategy 1: Try as a regular Blueprint asset
	FAssetData* Asset = FindBlueprintAsset(NameOrPath);
	if (Asset)
	{
		UBlueprint* BP = Cast<UBlueprint>(Asset->GetAsset());
		if (BP) return BP;
	}

	// Strategy 2: Try as a level blueprint (from a .umap)
	FAssetData* MapAsset = FindMapAsset(NameOrPath);
	if (MapAsset)
	{
		UWorld* World = Cast<UWorld>(MapAsset->GetAsset());
		if (World && World->PersistentLevel)
		{
			ULevelScriptBlueprint* LevelBP = World->PersistentLevel->GetLevelScriptBlueprint(/*bDontCreate=*/true);
			if (!LevelBP)
			{
				// CLAUDE-NOTE: a map that has never had its Level Blueprint opened has no
				// ULevelScriptBlueprint object at all, and every level-blueprint tool then failed
				// with "could not be retrieved". Creating it on demand is what the editor's own
				// "Open Level Blueprint" command does, so do the same here (an empty level script
				// is harmless and lets tools expose RenderStream parameters on fresh maps).
				LevelBP = World->PersistentLevel->GetLevelScriptBlueprint(/*bDontCreate=*/false);
				if (LevelBP)
				{
					UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Created level blueprint for map '%s' (it had none)"),
						*NameOrPath);
					World->PersistentLevel->MarkPackageDirty();
				}
			}
			if (LevelBP)
			{
				UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Loaded level blueprint from map '%s'"),
					*NameOrPath);
				return LevelBP;
			}
		}
		OutError = FString::Printf(TEXT("Map '%s' loaded but its level blueprint could not be retrieved. The map may not contain a level blueprint."), *NameOrPath);
		return nullptr;
	}

	OutError = FString::Printf(TEXT("Blueprint or map '%s' not found. Use list_blueprints to see available assets. Level blueprints are referenced by their map name (e.g. 'MAP_Ward')."), *NameOrPath);
	return nullptr;
}

TSharedPtr<FJsonObject> FBlueprintMCPServer::ParseBodyJson(const FString& Body)
{
	TSharedPtr<FJsonObject> JsonObj;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Body);
	FJsonSerializer::Deserialize(Reader, JsonObj);
	return JsonObj;
}

FString FBlueprintMCPServer::MakeErrorJson(const FString& Message)
{
	TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
	E->SetStringField(TEXT("error"), Message);
	return JsonToString(E);
}

FString FBlueprintMCPServer::MakeErrorJson(const FString& Message, const FString& ErrorCode)
{
	TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
	E->SetStringField(TEXT("error"), Message);
	E->SetStringField(TEXT("errorCode"), ErrorCode);
	return JsonToString(E);
}

FString FBlueprintMCPServer::UrlDecode(const FString& EncodedString)
{
	FString Result;
	Result.Reserve(EncodedString.Len());

	for (int32 i = 0; i < EncodedString.Len(); ++i)
	{
		TCHAR C = EncodedString[i];
		if (C == TEXT('+'))
		{
			Result += TEXT(' ');
		}
		else if (C == TEXT('%') && i + 2 < EncodedString.Len())
		{
			FString HexStr = EncodedString.Mid(i + 1, 2);
			int32 HexVal = 0;
			bool bValid = true;
			for (TCHAR H : HexStr)
			{
				HexVal <<= 4;
				if (H >= TEXT('0') && H <= TEXT('9'))
					HexVal += H - TEXT('0');
				else if (H >= TEXT('a') && H <= TEXT('f'))
					HexVal += 10 + H - TEXT('a');
				else if (H >= TEXT('A') && H <= TEXT('F'))
					HexVal += 10 + H - TEXT('A');
				else
				{
					bValid = false;
					break;
				}
			}
			if (bValid)
			{
				Result += (TCHAR)HexVal;
				i += 2;
			}
			else
			{
				Result += C;
			}
		}
		else
		{
			Result += C;
		}
	}
	return Result;
}

UEdGraphNode* FBlueprintMCPServer::FindNodeByGuid(
	UBlueprint* BP, const FString& GuidString, UEdGraph** OutGraph)
{
	FGuid TargetGuid;
	FGuid::Parse(GuidString, TargetGuid);

	TArray<UEdGraph*> AllGraphs;
	BP->GetAllGraphs(AllGraphs);

	for (UEdGraph* Graph : AllGraphs)
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node && Node->NodeGuid == TargetGuid)
			{
				if (OutGraph) *OutGraph = Graph;
				return Node;
			}
		}
	}
	return nullptr;
}

// ============================================================
// SEH wrappers for crash-safe compilation and saving.
// MSVC constraint: __try/__except functions must NOT contain C++
// objects with destructors. We factor the actual work into
// separate "inner" functions and only do try/except in thin wrappers.
// ============================================================
#if PLATFORM_WINDOWS

// Inner functions that do the actual C++ work (may have destructors)
static void CompileBlueprintInner(UBlueprint* BP, EBlueprintCompileOptions Opts)
{
	FKismetEditorUtilities::CompileBlueprint(BP, Opts, nullptr);
}

static void CompileBlueprintLogInner(UBlueprint* BP, EBlueprintCompileOptions Opts, FCompilerResultsLog* Log)
{
	FKismetEditorUtilities::CompileBlueprint(BP, Opts, Log);
}

static ESavePackageResult SavePackageInner(
	UPackage* Package, UObject* Asset, const TCHAR* Filename,
	FSavePackageArgs* SaveArgs)
{
	FSavePackageResultStruct Result = UPackage::Save(Package, Asset, Filename, *SaveArgs);
	return Result.Result;
}

// SEH wrappers — absolutely NO C++ objects with destructors here.
// EXCEPTION_EXECUTE_HANDLER = 1 (avoiding Windows.h include)
#pragma warning(push)
#pragma warning(disable: 4611) // interaction between '_setjmp' and C++ object destruction
int32 TryCompileBlueprintSEH(UBlueprint* BP, EBlueprintCompileOptions Opts)
{
	__try
	{
		CompileBlueprintInner(BP, Opts);
		return 0;
	}
	__except (1)
	{
		return -1;
	}
}

/** Same guard, with the compiler's own messages (used by write_graph_text). */
int32 TryCompileBlueprintLogSEH(UBlueprint* BP, EBlueprintCompileOptions Opts, FCompilerResultsLog* Log)
{
	__try
	{
		CompileBlueprintLogInner(BP, Opts, Log);
		return 0;
	}
	__except (1)
	{
		return -1;
	}
}

static int32 TrySavePackageSEH(
	UPackage* Package, UObject* Asset, const TCHAR* Filename,
	FSavePackageArgs* SaveArgs, ESavePackageResult* OutResult)
{
	__try
	{
		*OutResult = SavePackageInner(Package, Asset, Filename, SaveArgs);
		return 0;
	}
	__except (1)
	{
		*OutResult = ESavePackageResult::Error;
		return -1;
	}
}

static void RefreshAllNodesInner(UBlueprint* BP)
{
	FBlueprintEditorUtils::RefreshAllNodes(BP);
}

int32 TryRefreshAllNodesSEH(UBlueprint* BP)
{
	__try
	{
		RefreshAllNodesInner(BP);
		return 0;
	}
	__except (1)
	{
		return -1;
	}
}

// Inner: create expression, register in material, and trigger PostEditChange.
// All of this may crash for classes that are effectively abstract.
static void AddMaterialExpressionInner(
	UObject* Owner, UClass* ExprClass, UMaterial* Material, UMaterialFunction* MatFunc,
	int32 PosX, int32 PosY, UMaterialExpression** OutExpr)
{
	*OutExpr = NewObject<UMaterialExpression>(Owner, ExprClass);
	if (!*OutExpr) return;

	(*OutExpr)->MaterialExpressionEditorX = PosX;
	(*OutExpr)->MaterialExpressionEditorY = PosY;

	if (Material)
	{
		Material->GetExpressionCollection().AddExpression(*OutExpr);
		if (Material->MaterialGraph)
		{
			Material->MaterialGraph->RebuildGraph();
		}
		Material->PreEditChange(nullptr);
		Material->PostEditChange();
		Material->MarkPackageDirty();
	}
	else if (MatFunc)
	{
		MatFunc->GetExpressionCollection().AddExpression(*OutExpr);
		MatFunc->PreEditChange(nullptr);
		MatFunc->PostEditChange();
		MatFunc->MarkPackageDirty();
	}
}

// Inner: remove a bad expression from a material after a crash
static void CleanupBadExpressionInner(UMaterial* Material, UMaterialFunction* MatFunc, UMaterialExpression* BadExpr)
{
	if (!BadExpr) return;
	if (Material)
	{
		Material->GetExpressionCollection().RemoveExpression(BadExpr);
		if (Material->MaterialGraph)
		{
			Material->MaterialGraph->RebuildGraph();
		}
	}
	else if (MatFunc)
	{
		MatFunc->GetExpressionCollection().RemoveExpression(BadExpr);
	}
	BadExpr->MarkAsGarbage();
}

int32 TryAddMaterialExpressionSEH(
	UObject* Owner, UClass* ExprClass, UMaterial* Material, UMaterialFunction* MatFunc,
	int32 PosX, int32 PosY, UMaterialExpression** OutExpr)
{
	__try
	{
		AddMaterialExpressionInner(Owner, ExprClass, Material, MatFunc, PosX, PosY, OutExpr);
		return 0;
	}
	__except (1)
	{
		// Try to clean up the partially-added expression
		__try
		{
			CleanupBadExpressionInner(Material, MatFunc, *OutExpr);
		}
		__except (1)
		{
			// Cleanup also crashed — nothing more we can do
		}
		*OutExpr = nullptr;
		return -1;
	}
}
#pragma warning(pop)

#endif // PLATFORM_WINDOWS

// ============================================================
// Start / Stop / ProcessOneRequest
// ============================================================

// ============================================================
// External endpoint registry (extension seam for optional sibling plugins)
// ============================================================

// CLAUDE-NOTE: function-local static rather than a namespace-scope global so registration from
// another module's StartupModule() is safe regardless of static init order across DLLs — the
// registry is constructed on first use, which is the first RegisterExternalEndpoint call.
static TArray<FBlueprintMCPServer::FExternalEndpoint>& ExternalEndpointRegistry()
{
	static TArray<FBlueprintMCPServer::FExternalEndpoint> Registry;
	return Registry;
}

static bool GExternalEndpointsBound = false;

void FBlueprintMCPServer::RegisterExternalEndpoint(FExternalEndpoint Endpoint)
{
	if (Endpoint.Route.IsEmpty() || Endpoint.EndpointKey.IsEmpty() || !Endpoint.Handler)
	{
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: rejected malformed external endpoint '%s'."), *Endpoint.Route);
		return;
	}

	for (const FExternalEndpoint& Existing : ExternalEndpointRegistry())
	{
		if (Existing.EndpointKey == Endpoint.EndpointKey || Existing.Route == Endpoint.Route)
		{
			UE_LOG(LogTemp, Error,
				TEXT("BlueprintMCP: duplicate external endpoint '%s' (key '%s') ignored."),
				*Endpoint.Route, *Endpoint.EndpointKey);
			return;
		}
	}

	if (GExternalEndpointsBound)
	{
		// Not fatal, but the endpoint will 404 — say so loudly rather than let it look registered.
		UE_LOG(LogTemp, Warning,
			TEXT("BlueprintMCP: external endpoint '%s' registered AFTER the server bound its routes; ")
			TEXT("it will not be reachable. Register from StartupModule()."), *Endpoint.Route);
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: registered external endpoint %s"), *Endpoint.Route);
	ExternalEndpointRegistry().Add(MoveTemp(Endpoint));
}

const TArray<FBlueprintMCPServer::FExternalEndpoint>& FBlueprintMCPServer::GetExternalEndpoints()
{
	return ExternalEndpointRegistry();
}

bool FBlueprintMCPServer::HaveExternalEndpointsBeenBound()
{
	return GExternalEndpointsBound;
}

bool FBlueprintMCPServer::Start(int32 InPort, bool bEditorMode)
{
	Port = InPort;
	bIsEditor = bEditorMode;

	// Scan asset registry
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Scanning asset registry..."));
	FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	ARM.Get().SearchAllAssets(true);
	ARM.Get().GetAssetsByClass(UBlueprint::StaticClass()->GetClassPathName(), AllBlueprintAssets, true);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Found %d Blueprint assets."), AllBlueprintAssets.Num());

	// Also scan for map assets (level blueprints live inside .umap packages)
	ARM.Get().GetAssetsByClass(UWorld::StaticClass()->GetClassPathName(), AllMapAssets, false);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Found %d Map assets (potential level blueprints)."), AllMapAssets.Num());

	// Scan for Material assets
	ARM.Get().GetAssetsByClass(UMaterial::StaticClass()->GetClassPathName(), AllMaterialAssets, false);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Found %d Material assets."), AllMaterialAssets.Num());

	// Scan for Material Instance assets
	ARM.Get().GetAssetsByClass(UMaterialInstanceConstant::StaticClass()->GetClassPathName(), AllMaterialInstanceAssets, false);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Found %d Material Instance assets."), AllMaterialInstanceAssets.Num());

	// Scan for Material Function assets
	ARM.Get().GetAssetsByClass(UMaterialFunction::StaticClass()->GetClassPathName(), AllMaterialFunctionAssets, false);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Found %d Material Function assets."), AllMaterialFunctionAssets.Num());

	// CLAUDE-NOTE: probe the port BEFORE binding routes or starting listeners. The old check (connect to
	// 127.0.0.1:Port after StartAllListeners) passes whenever ANY process listens there — e.g. a second
	// editor started while a frozen first one still held 9847 logged "Server listening" without ever
	// serving, and the subsystem's retry never ran (2026-12-03, MyLab_5_6). A plain bind is exclusive
	// on 127.0.0.1 (the engine listener does not set SO_REUSEADDR by default), so it tells us the truth.
	if (!IsPortFree(Port))
	{
		UE_LOG(LogTemp, Error,
			TEXT("BlueprintMCP: port %d is already in use by another process (often another Unreal editor, or one that is frozen or still closing). MCP server NOT started."),
			Port);
		return false;
	}

	// Start HTTP server
	FHttpServerModule& HttpModule = FModuleManager::LoadModuleChecked<FHttpServerModule>("HTTPServer");
	HttpRouter = HttpModule.GetHttpRouter(Port);
	if (!HttpRouter.IsValid())
	{
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: Failed to create HTTP router on port %d"), Port);
		return false;
	}

	// Same name and call shape as IHttpRouter, so every `Router->BindRoute(...)` below records its
	// handle without touching the call sites (see the RouteHandles note in the header).
	struct FTrackingRouter
	{
		FBlueprintMCPServer* Owner;
		FHttpRouteHandle BindRoute(const FHttpPath& HttpPath, const EHttpServerRequestVerbs& HttpVerbs, const FHttpRequestHandler& Handler)
		{
			FHttpRouteHandle Handle = Owner->HttpRouter->BindRoute(HttpPath, HttpVerbs, Handler);
			if (Handle.IsValid())
			{
				Owner->RouteHandles.Add(Handle);
			}
			else
			{
				++Owner->DuplicateRouteCount;
				UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: route %s was already bound (stale handler from an earlier server instance)."), *HttpPath.GetPath());
			}
			return Handle;
		}
	};
	TSharedPtr<FTrackingRouter> Router = MakeShared<FTrackingRouter>(FTrackingRouter{ this });
	DuplicateRouteCount = 0;

	// Lambda that creates a queued handler — dispatches work to main thread
	auto QueuedHandler = [this](const FString& Endpoint)
	{
		return FHttpRequestHandler::CreateLambda(
			[this, Endpoint](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				TSharedPtr<FPendingRequest> Req = MakeShared<FPendingRequest>();
				Req->Endpoint = Endpoint;
				Req->QueryParams = Request.QueryParams;
				// Capture POST body as UTF-8 string
				if (Request.Body.Num() > 0)
				{
					TArray<uint8> NullTerminated(Request.Body);
					NullTerminated.Add(0);
					Req->Body = UTF8_TO_TCHAR((const ANSICHAR*)NullTerminated.GetData());
				}
				Req->OnComplete = OnComplete;
				RequestQueue.Enqueue(Req);
				return true;
			});
	};

	// /api/health — answered directly on HTTP thread (no asset access)
	Router->BindRoute(FHttpPath(TEXT("/api/health")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("status"), TEXT("ok"));
				J->SetStringField(TEXT("mode"), bIsEditor ? TEXT("editor") : TEXT("commandlet"));
				J->SetNumberField(TEXT("blueprintCount"), AllBlueprintAssets.Num());
				J->SetNumberField(TEXT("mapCount"), AllMapAssets.Num());
				J->SetNumberField(TEXT("materialCount"), AllMaterialAssets.Num());
				J->SetNumberField(TEXT("materialInstanceCount"), AllMaterialInstanceAssets.Num());
				J->SetNumberField(TEXT("materialFunctionCount"), AllMaterialFunctionAssets.Num());
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					JsonToString(J), TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));

	// /api/task-status — answered directly on the HTTP thread (thread-safe map read) so background
	// task progress stays queryable even while the game thread is blocked inside a long operation.
	Router->BindRoute(FHttpPath(TEXT("/api/task-status")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					HandleTaskStatus(Request.QueryParams), TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));

	// /api/shutdown — request graceful engine exit (commandlet only)
	Router->BindRoute(FHttpPath(TEXT("/api/shutdown")), EHttpServerRequestVerbs::VERB_POST,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				if (bIsEditor)
				{
					J->SetStringField(TEXT("error"), TEXT("Cannot shut down the editor's MCP server."));
				}
				else
				{
					J->SetStringField(TEXT("status"), TEXT("shutting_down"));
					RequestEngineExit(TEXT("BlueprintMCP /api/shutdown"));
				}
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					JsonToString(J), TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));

	// /api/rescan — re-scan asset registry and refresh cached asset lists (game thread)
	Router->BindRoute(FHttpPath(TEXT("/api/rescan")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("rescan")));

	// /api/list — answered directly (only reads immutable asset list)
	Router->BindRoute(FHttpPath(TEXT("/api/list")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				FString Resp = HandleList(Request.QueryParams);
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					Resp, TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));

	// Queued (need main thread for LoadObject)
	Router->BindRoute(FHttpPath(TEXT("/api/blueprint")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("blueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/graph")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("graph")));
	Router->BindRoute(FHttpPath(TEXT("/api/search")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("search")));

	// Reference finder + write tools
	Router->BindRoute(FHttpPath(TEXT("/api/references")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("references")));
	Router->BindRoute(FHttpPath(TEXT("/api/replace-function-calls")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("replaceFunctionCalls")));
	Router->BindRoute(FHttpPath(TEXT("/api/change-variable-type")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("changeVariableType")));
	Router->BindRoute(FHttpPath(TEXT("/api/change-function-param-type")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("changeFunctionParamType")));
	Router->BindRoute(FHttpPath(TEXT("/api/delete-asset")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("deleteAsset")));
	Router->BindRoute(FHttpPath(TEXT("/api/test-save")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("testSave")));
	Router->BindRoute(FHttpPath(TEXT("/api/skeleton")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("skeleton")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-skeleton-socket")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addSkeletonSocket")));
	Router->BindRoute(FHttpPath(TEXT("/api/montage-read")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("montageRead")));
	Router->BindRoute(FHttpPath(TEXT("/api/montage-edit")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("montageEdit")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-skeleton-socket")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeSkeletonSocket")));
	Router->BindRoute(FHttpPath(TEXT("/api/copy-skeleton-sockets")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("copySkeletonSockets")));
	Router->BindRoute(FHttpPath(TEXT("/api/rebuild-groom-bindings")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("rebuildGroomBindings")));
	Router->BindRoute(FHttpPath(TEXT("/api/connect-pins")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("connectPins")));
	Router->BindRoute(FHttpPath(TEXT("/api/disconnect-pin")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("disconnectPin")));
	Router->BindRoute(FHttpPath(TEXT("/api/refresh-all-nodes")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("refreshAllNodes")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-pin-default")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setPinDefault")));
	Router->BindRoute(FHttpPath(TEXT("/api/move-node")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("moveNode")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-node-comment")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getNodeComment")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-node-comment")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setNodeComment")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-pin-info")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getPinInfo")));
	Router->BindRoute(FHttpPath(TEXT("/api/check-pin-compatibility")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("checkPinCompatibility")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-classes")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listClasses")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-functions")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listFunctions")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-properties")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listProperties")));
	Router->BindRoute(FHttpPath(TEXT("/api/change-struct-node-type")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("changeStructNodeType")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-function-parameter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeFunctionParameter")));
	Router->BindRoute(FHttpPath(TEXT("/api/delete-node")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("deleteNode")));
	Router->BindRoute(FHttpPath(TEXT("/api/duplicate-nodes")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("duplicateNodes")));
	Router->BindRoute(FHttpPath(TEXT("/api/search-by-type")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("searchByType")));
	Router->BindRoute(FHttpPath(TEXT("/api/validate-blueprint")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("validateBlueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/validate-all-blueprints")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("validateAllBlueprints")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-node")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addNode")));
	Router->BindRoute(FHttpPath(TEXT("/api/build-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("buildGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/graph-spec")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("graphSpec")));
	Router->BindRoute(FHttpPath(TEXT("/api/apply-graph-spec")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("applyGraphSpec")));
	Router->BindRoute(FHttpPath(TEXT("/api/widget-spec")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("widgetSpec")));
	Router->BindRoute(FHttpPath(TEXT("/api/apply-widget-spec")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("applyWidgetSpec")));
	Router->BindRoute(FHttpPath(TEXT("/api/write-widget-animation")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("writeWidgetAnimation")));
	Router->BindRoute(FHttpPath(TEXT("/api/widget-preview")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("widgetPreview")));
	Router->BindRoute(FHttpPath(TEXT("/api/metasound-nodes")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("metaSoundNodes")));
	Router->BindRoute(FHttpPath(TEXT("/api/metasound-spec")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("metaSoundSpec")));
	Router->BindRoute(FHttpPath(TEXT("/api/render-sound")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("renderSound")));
	Router->BindRoute(FHttpPath(TEXT("/api/behavior-tree")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("behaviorTree")));
	Router->BindRoute(FHttpPath(TEXT("/api/apply-behavior-tree")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("applyBehaviorTree")));
	Router->BindRoute(FHttpPath(TEXT("/api/behavior-tree-nodes")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("behaviorTreeNodes")));
	Router->BindRoute(FHttpPath(TEXT("/api/blackboard")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("blackboard")));
	Router->BindRoute(FHttpPath(TEXT("/api/gameplay-tags")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("gameplayTags")));
	Router->BindRoute(FHttpPath(TEXT("/api/project-settings")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("projectSettings")));
	Router->BindRoute(FHttpPath(TEXT("/api/edit-enum")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("editEnum")));
	Router->BindRoute(FHttpPath(TEXT("/api/physics-asset")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("physicsAsset")));
	Router->BindRoute(FHttpPath(TEXT("/api/pie-input")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pieInput")));
	Router->BindRoute(FHttpPath(TEXT("/api/gameplay-ability")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("gameplayAbility")));
	Router->BindRoute(FHttpPath(TEXT("/api/gameplay-cue")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("gameplayCue")));
	Router->BindRoute(FHttpPath(TEXT("/api/edit-struct")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("editStruct")));
	Router->BindRoute(FHttpPath(TEXT("/api/texture-pixels")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("texturePixels")));
	Router->BindRoute(FHttpPath(TEXT("/api/env-query")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("envQuery")));
	Router->BindRoute(FHttpPath(TEXT("/api/gas-info")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("gasInfo")));
	Router->BindRoute(FHttpPath(TEXT("/api/gameplay-effect")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("gameplayEffect")));
	Router->BindRoute(FHttpPath(TEXT("/api/rename-asset")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("renameAsset")));
	Router->BindRoute(FHttpPath(TEXT("/api/reparent-blueprint")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("reparentBlueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-blueprint-default")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setBlueprintDefault")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-blueprint")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createBlueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-struct")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createStruct")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-enum")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createEnum")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-struct-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addStructProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-struct-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeStructProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/delete-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("deleteGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/rename-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("renameGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-variable")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addVariable")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-variable")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeVariable")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-variable-metadata")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setVariableMetadata")));

	// Interface tools
	Router->BindRoute(FHttpPath(TEXT("/api/add-interface")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addInterface")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-interface")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeInterface")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-interfaces")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listInterfaces")));

	// Event Dispatcher tools
	Router->BindRoute(FHttpPath(TEXT("/api/add-event-dispatcher")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addEventDispatcher")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-event-dispatchers")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listEventDispatchers")));

	// Function parameter tools
	Router->BindRoute(FHttpPath(TEXT("/api/add-function-parameter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addFunctionParameter")));

	// Component tools
	Router->BindRoute(FHttpPath(TEXT("/api/add-component")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addComponent")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-component")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeComponent")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-components")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listComponents")));

	// Snapshot / Safety tools
	Router->BindRoute(FHttpPath(TEXT("/api/snapshot-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("snapshotGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/diff-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("diffGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/restore-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("restoreGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/find-disconnected-pins")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("findDisconnectedPins")));
	Router->BindRoute(FHttpPath(TEXT("/api/analyze-rebuild-impact")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("analyzeRebuildImpact")));
	Router->BindRoute(FHttpPath(TEXT("/api/diff-blueprints")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("diffBlueprints")));

	// Material read-only tools (Phase 1)
	Router->BindRoute(FHttpPath(TEXT("/api/materials")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				FString Resp = HandleListMaterials(Request.QueryParams);
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					Resp, TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));
	Router->BindRoute(FHttpPath(TEXT("/api/material")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("getMaterial")));
	Router->BindRoute(FHttpPath(TEXT("/api/material-graph")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("getMaterialGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/describe-material")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("describeMaterial")));
	Router->BindRoute(FHttpPath(TEXT("/api/search-materials")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("searchMaterials")));
	Router->BindRoute(FHttpPath(TEXT("/api/material-references")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("findMaterialReferences")));

	// Material mutation tools (Phase 2)
	Router->BindRoute(FHttpPath(TEXT("/api/create-material")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createMaterial")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-material-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setMaterialProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-material-expression")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addMaterialExpression")));
	Router->BindRoute(FHttpPath(TEXT("/api/delete-material-expression")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("deleteMaterialExpression")));
	Router->BindRoute(FHttpPath(TEXT("/api/connect-material-pins")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("connectMaterialPins")));
	Router->BindRoute(FHttpPath(TEXT("/api/disconnect-material-pin")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("disconnectMaterialPin")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-expression-value")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setExpressionValue")));
	Router->BindRoute(FHttpPath(TEXT("/api/move-material-expression")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("moveMaterialExpression")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-material-scalar-default")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setMaterialScalarDefault")));
	Router->BindRoute(FHttpPath(TEXT("/api/reset-transaction-buffer")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("resetTransactionBuffer")));

	// Material instance tools (Phase 3)
	Router->BindRoute(FHttpPath(TEXT("/api/create-material-instance")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createMaterialInstance")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-material-instance-parameter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setMaterialInstanceParameter")));
	Router->BindRoute(FHttpPath(TEXT("/api/material-instance-params")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("getMaterialInstanceParams")));
	Router->BindRoute(FHttpPath(TEXT("/api/reparent-material-instance")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("reparentMaterialInstance")));

	// Material function tools (Phase 4)
	Router->BindRoute(FHttpPath(TEXT("/api/material-functions")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
			{
				FString Resp = HandleListMaterialFunctions(Request.QueryParams);
				TUniquePtr<FHttpServerResponse> R = FHttpServerResponse::Create(
					Resp, TEXT("application/json"));
				OnComplete(MoveTemp(R));
				return true;
			}));
	Router->BindRoute(FHttpPath(TEXT("/api/material-function")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("getMaterialFunction")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-material-function")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createMaterialFunction")));

	// Material snapshot/diff/restore (Phase 5)
	Router->BindRoute(FHttpPath(TEXT("/api/snapshot-material-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("snapshotMaterialGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/diff-material-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("diffMaterialGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/restore-material-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("restoreMaterialGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/validate-material")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("validateMaterial")));

	// Animation Blueprint tools
	Router->BindRoute(FHttpPath(TEXT("/api/create-anim-blueprint")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createAnimBlueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-anim-state")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addAnimState")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-anim-state")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeAnimState")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-anim-transition")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addAnimTransition")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-transition-rule")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setTransitionRule")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-anim-node-properties")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setAnimNodeProperties")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-anim-node")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addAnimNode")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-state-machine")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addStateMachine")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-state-animation")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setStateAnimation")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-anim-slots")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listAnimSlots")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-sync-groups")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listSyncGroups")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-blend-space")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createBlendSpace")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-blend-space-samples")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setBlendSpaceSamples")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-state-blend-space")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setStateBlendSpace")));

	// Mirror Data Table editing
	Router->BindRoute(FHttpPath(TEXT("/api/list-mirror-table-rows")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listMirrorTableRows")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-mirror-table-rows")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setMirrorTableRows")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-mirror-table-rows")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeMirrorTableRows")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-mirror-table")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createMirrorTable")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-blend-profile")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setBlendProfile")));

	// Groom Binding asset tools
	Router->BindRoute(FHttpPath(TEXT("/api/list-groom-bindings")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("listGroomBindings")));
	Router->BindRoute(FHttpPath(TEXT("/api/duplicate-groom-binding")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("duplicateGroomBinding")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-groom-binding-target-mesh")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setGroomBindingTargetMesh")));

	// Console command execution
	Router->BindRoute(FHttpPath(TEXT("/api/exec")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("exec")));

	// CLAUDE-NOTE: Python execution bridge — runs arbitrary UE Editor Python (full reflected API,
	// incl. PCG) and returns captured output. Enables scripting features that have no dedicated tool.
	Router->BindRoute(FHttpPath(TEXT("/api/run-python")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("runPython")));

	// CLAUDE-NOTE: PCG graph authoring (graph user-parameters + override-pin binding) — see
	// BlueprintMCPHandlers_PCG.cpp. Enables native parameter-driven PCG (e.g. a Blueprint driving
	// per-mesh Count/Size on a scatter graph) which the reflected Python API can't author.
	Router->BindRoute(FHttpPath(TEXT("/api/pcg-add-user-param")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pcgAddUserParam")));
	Router->BindRoute(FHttpPath(TEXT("/api/pcg-list-user-params")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pcgListUserParams")));
	Router->BindRoute(FHttpPath(TEXT("/api/pcg-remove-user-param")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pcgRemoveUserParam")));
	Router->BindRoute(FHttpPath(TEXT("/api/pcg-set-user-param")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pcgSetUserParam")));
	Router->BindRoute(FHttpPath(TEXT("/api/pcg-bind-override")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pcgBindOverride")));

	// Viewport screenshots
	Router->BindRoute(FHttpPath(TEXT("/api/take-screenshot")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("takeScreenshot")));
	Router->BindRoute(FHttpPath(TEXT("/api/take-high-res-screenshot")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("takeHighResScreenshot")));
	Router->BindRoute(FHttpPath(TEXT("/api/viewport-capture")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("viewportCapture")));
	Router->BindRoute(FHttpPath(TEXT("/api/capture-view")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("captureView")));
	Router->BindRoute(FHttpPath(TEXT("/api/scene-digest")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("sceneDigest")));

	// Lighting
	Router->BindRoute(FHttpPath(TEXT("/api/list-lights")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listLights")));
	Router->BindRoute(FHttpPath(TEXT("/api/spawn-light")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("spawnLight")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-light-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setLightProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-renderer-state")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getRendererState")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-renderer-mode")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setRendererMode")));
	Router->BindRoute(FHttpPath(TEXT("/api/configure-post-process")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("configurePostProcess")));
	Router->BindRoute(FHttpPath(TEXT("/api/spawn-sky")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("spawnSky")));
	Router->BindRoute(FHttpPath(TEXT("/api/validate-lighting")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("validateLighting")));
	Router->BindRoute(FHttpPath(TEXT("/api/open-level")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("openLevel")));
	Router->BindRoute(FHttpPath(TEXT("/api/new-level")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("newLevel")));

	// PIE control
	Router->BindRoute(FHttpPath(TEXT("/api/start-pie")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("startPie")));
	Router->BindRoute(FHttpPath(TEXT("/api/stop-pie")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("stopPie")));
	Router->BindRoute(FHttpPath(TEXT("/api/is-pie-running")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("isPieRunning")));

	// CLAUDE-NOTE: routes below were missing entirely -- their handlers were implemented and
	// declared but never bound, so the matching MCP tools were advertised to agents and 404'd
	// at runtime. Adding a handler requires BOTH a BindRoute here AND a HandlerMap entry in
	// RegisterHandlers(); forgetting either produces exactly that silent failure.
	Router->BindRoute(FHttpPath(TEXT("/api/actor-properties")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("actorProperties")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-widget")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addWidget")));
	Router->BindRoute(FHttpPath(TEXT("/api/attach-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("attachActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/begin-transaction")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("beginTransaction")));
	Router->BindRoute(FHttpPath(TEXT("/api/bind-widget-event")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("bindWidgetEvent")));
	Router->BindRoute(FHttpPath(TEXT("/api/clear-output-log")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("clearOutputLog")));
	Router->BindRoute(FHttpPath(TEXT("/api/clear-selection")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("clearSelection")));
	Router->BindRoute(FHttpPath(TEXT("/api/ui-find")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("uiFind")));
	Router->BindRoute(FHttpPath(TEXT("/api/ui-click")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("uiClick")));
	Router->BindRoute(FHttpPath(TEXT("/api/ui-set-text")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("uiSetText")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-curve-table")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createCurveTable")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-data-asset")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createDataAsset")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-data-table")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createDataTable")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-widget-blueprint")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createWidgetBlueprint")));
	Router->BindRoute(FHttpPath(TEXT("/api/current-level")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("currentLevel")));
	Router->BindRoute(FHttpPath(TEXT("/api/delete-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("deleteActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/detach-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("detachActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/duplicate-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("duplicateActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/editor-notification")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("editorNotification")));
	Router->BindRoute(FHttpPath(TEXT("/api/end-transaction")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("endTransaction")));
	Router->BindRoute(FHttpPath(TEXT("/api/find-actors-by-class")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("findActorsByClass")));
	Router->BindRoute(FHttpPath(TEXT("/api/find-actors-by-tag")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("findActorsByTag")));
	Router->BindRoute(FHttpPath(TEXT("/api/find-actors-in-radius")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("findActorsInRadius")));
	Router->BindRoute(FHttpPath(TEXT("/api/focus-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("focusActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-actor-bounds")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getActorBounds")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-cvar")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getCvar")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-dirty-packages")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getDirtyPackages")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-frame-timing")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getFrameTiming")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-editor-selection")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getEditorSelection")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-level-info")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getLevelInfo")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-output-log")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getOutputLog")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-viewport-camera")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getViewportCamera")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-widget-properties")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getWidgetProperties")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-actors")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("listActors")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-cvars")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listCvars")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-sublevels")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listSublevels")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-widget-tree")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listWidgetTree")));
	Router->BindRoute(FHttpPath(TEXT("/api/load-sublevel")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("loadSublevel")));
	Router->BindRoute(FHttpPath(TEXT("/api/move-widget")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("moveWidget")));
	Router->BindRoute(FHttpPath(TEXT("/api/navigate-content-browser")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("navigateContentBrowser")));
	Router->BindRoute(FHttpPath(TEXT("/api/open-asset-editor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("openAssetEditor")));
	Router->BindRoute(FHttpPath(TEXT("/api/pie-get-player-transform")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pieGetPlayerTransform")));
	Router->BindRoute(FHttpPath(TEXT("/api/pie-pause")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("piePause")));
	Router->BindRoute(FHttpPath(TEXT("/api/pie-query-actors")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pieQueryActors")));
	Router->BindRoute(FHttpPath(TEXT("/api/pie-teleport-player")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("pieTeleportPlayer")));
	Router->BindRoute(FHttpPath(TEXT("/api/raycast")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("raycast")));
	Router->BindRoute(FHttpPath(TEXT("/api/redo")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("redo")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-widget")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeWidget")));
	Router->BindRoute(FHttpPath(TEXT("/api/rename-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("renameActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/save-all")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("saveAll")));
	Router->BindRoute(FHttpPath(TEXT("/api/screenshot-graph")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("screenshotGraph")));
	Router->BindRoute(FHttpPath(TEXT("/api/selected-actors")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("selectedActors")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-mobility")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorMobility")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-physics")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorPhysics")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-tags")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorTags")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-transform")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorTransform")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-actor-visibility")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setActorVisibility")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-cvar")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setCvar")));
	Router->BindRoute(FHttpPath(TEXT("/api/landscape-import-heightmap")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("landscapeImportHeightmap")));
	Router->BindRoute(FHttpPath(TEXT("/api/landscape-export-heightmap")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("landscapeExportHeightmap")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-editor-selection")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setEditorSelection")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-game-view")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setGameView")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-realtime-rendering")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setRealtimeRendering")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-show-flags")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setShowFlags")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-view-mode")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setViewMode")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-viewport-camera")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setViewportCamera")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-viewport-type")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setViewportType")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-widget-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setWidgetProperty")));
	Router->BindRoute(FHttpPath(TEXT("/api/spawn-actor")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("spawnActor")));
	Router->BindRoute(FHttpPath(TEXT("/api/undo")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("undo")));
	Router->BindRoute(FHttpPath(TEXT("/api/unload-sublevel")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("unloadSublevel")));

	// Niagara tools (Tier 1: asset creation + introspection)
	Router->BindRoute(FHttpPath(TEXT("/api/create-niagara-system")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createNiagaraSystem")));
	Router->BindRoute(FHttpPath(TEXT("/api/create-niagara-emitter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("createNiagaraEmitter")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-emitter-to-system")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addEmitterToSystem")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-niagara-systems")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("listNiagaraSystems")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-niagara-system-summary")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getNiagaraSystemSummary")));
	Router->BindRoute(FHttpPath(TEXT("/api/get-niagara-emitter-summary")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("getNiagaraEmitterSummary")));

	// Niagara tools (Tier 2: stack authoring)
	Router->BindRoute(FHttpPath(TEXT("/api/add-niagara-module")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addNiagaraModule")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-niagara-renderer")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addNiagaraRenderer")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-module-input")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setModuleInput")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-system-module-input")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setSystemModuleInput")));
	Router->BindRoute(FHttpPath(TEXT("/api/add-user-parameter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("addUserParameter")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-user-parameter-default")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setUserParameterDefault")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-module-library")), EHttpServerRequestVerbs::VERB_GET,
		QueuedHandler(TEXT("listModuleLibrary")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-emitter-sim-target")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setEmitterSimTarget")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-niagara-renderer")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeNiagaraRenderer")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-user-parameter")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeUserParameter")));
	Router->BindRoute(FHttpPath(TEXT("/api/remove-emitter-from-system")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("removeEmitterFromSystem")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-emitter-modules")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listEmitterModules")));
	Router->BindRoute(FHttpPath(TEXT("/api/list-module-inputs")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("listModuleInputs")));
	Router->BindRoute(FHttpPath(TEXT("/api/set-renderer-property")), EHttpServerRequestVerbs::VERB_POST,
		QueuedHandler(TEXT("setRendererProperty")));

	// CLAUDE-NOTE: bind endpoints contributed by optional sibling plugins through the SAME
	// QueuedHandler path as built-ins, so they inherit game-thread marshalling for free.
	for (const FExternalEndpoint& Ext : GetExternalEndpoints())
	{
		Router->BindRoute(FHttpPath(Ext.Route),
			Ext.bIsPost ? EHttpServerRequestVerbs::VERB_POST : EHttpServerRequestVerbs::VERB_GET,
			QueuedHandler(Ext.EndpointKey));
	}
	GExternalEndpointsBound = true;
	if (GetExternalEndpoints().Num() > 0)
	{
		UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: bound %d external endpoint(s)."),
			GetExternalEndpoints().Num());
	}

	// Register TMap dispatch handlers
	RegisterHandlers();

	if (DuplicateRouteCount > 0)
	{
		// Requests on those paths would reach a deleted server: refuse to start rather than crash later.
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: %d route(s) were already bound; MCP server NOT started. Restart the editor."), DuplicateRouteCount);
		UnbindAllRoutes();
		return false;
	}

	HttpModule.StartAllListeners();

	// Verify our listener now accepts connections. The port was free a moment ago (IsPortFree above),
	// so a successful connect here means our listener, not someone else's.
	bool bListenerReady = false;
	for (int32 Attempt = 0; Attempt < 5; ++Attempt)
	{
		FSocket* TestSocket = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->CreateSocket(NAME_Stream, TEXT("BlueprintMCP bind test"), false);
		if (TestSocket)
		{
			TSharedRef<FInternetAddr> Addr = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->CreateInternetAddr();
			bool bIsValid = false;
			Addr->SetIp(TEXT("127.0.0.1"), bIsValid);
			Addr->SetPort(Port);
			bool bConnected = TestSocket->Connect(*Addr);
			TestSocket->Close();
			ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(TestSocket);

			if (bConnected)
			{
				bListenerReady = true;
				break;
			}
		}
		UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP: Bind check attempt %d/5 failed on port %d, retrying..."), Attempt + 1, Port);
		FPlatformProcess::Sleep(1.0f);
	}

	if (!bListenerReady)
	{
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: Failed to bind HTTP listener on port %d. Port may be in use."), Port);
		HttpModule.StopAllListeners();
		UnbindAllRoutes();
		return false;
	}

	bRunning = true;
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Server listening on http://localhost:%d"), Port);
	return true;
}

bool FBlueprintMCPServer::IsPortFree(int32 InPort)
{
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	FSocket* Probe = SocketSubsystem ? SocketSubsystem->CreateSocket(NAME_Stream, TEXT("BlueprintMCP port probe"), false) : nullptr;
	if (!Probe)
	{
		return true; // cannot tell; let the listener try and the connect check judge
	}
	TSharedRef<FInternetAddr> Addr = SocketSubsystem->CreateInternetAddr();
	bool bIsValid = false;
	Addr->SetIp(TEXT("127.0.0.1"), bIsValid);
	Addr->SetPort(InPort);
	const bool bBound = Probe->Bind(*Addr);
	Probe->Close();
	SocketSubsystem->DestroySocket(Probe);
	return bBound;
}

void FBlueprintMCPServer::UnbindAllRoutes()
{
	if (HttpRouter.IsValid())
	{
		for (const FHttpRouteHandle& Handle : RouteHandles)
		{
			if (Handle.IsValid())
			{
				HttpRouter->UnbindRoute(Handle);
			}
		}
	}
	RouteHandles.Reset();
	HttpRouter.Reset();
}

void FBlueprintMCPServer::Stop()
{
	// Unbind even if not running: a half-started server may still own routes.
	UnbindAllRoutes();
	if (!bRunning) return;

	FHttpServerModule& HttpModule = FModuleManager::LoadModuleChecked<FHttpServerModule>("HTTPServer");
	HttpModule.StopAllListeners();
	bRunning = false;
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Server stopped."));
}

bool FBlueprintMCPServer::ProcessOneRequest()
{
	bool bDidWork = false;

	TSharedPtr<FPendingRequest> Req;
	if (RequestQueue.Dequeue(Req))
	{
		bDidWork = true;

		FString Response;
		const FString* AsyncParam = Req->QueryParams.Find(TEXT("async"));
		const bool bAsync = AsyncParam && (*AsyncParam == TEXT("1") || *AsyncParam == TEXT("true"));

		if (bAsync && HandlerMap.Contains(Req->Endpoint))
		{
			// Detach: answer immediately with a task id; the work runs on a later tick with no
			// client socket held open. See the CLAUDE-NOTE on the task members in the header.
			const FString TaskId = FString::Printf(TEXT("task_%d"), ++TaskCounter);
			TSharedPtr<FBackgroundTask> Task = MakeShared<FBackgroundTask>();
			Task->Id = TaskId;
			Task->Endpoint = Req->Endpoint;
			Task->QueryParams = Req->QueryParams;
			Task->Body = Req->Body;
			Task->CreatedAt = FDateTime::UtcNow();
			{
				FScopeLock Lock(&TasksLock);
				Tasks.Add(TaskId, Task);
				TaskIdOrder.Add(TaskId);
				// Evict oldest COMPLETED tasks past the cap; never evict pending/running ones.
				for (int32 i = 0; i < TaskIdOrder.Num() && Tasks.Num() > MaxRetainedTasks; )
				{
					TSharedPtr<FBackgroundTask>* Old = Tasks.Find(TaskIdOrder[i]);
					if (Old && (*Old)->State == EBackgroundTaskState::Done)
					{
						Tasks.Remove(TaskIdOrder[i]);
						TaskIdOrder.RemoveAt(i);
					}
					else
					{
						++i;
					}
				}
			}
			PendingTaskIds.Enqueue(TaskId);

			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetBoolField(TEXT("success"), true);
			J->SetStringField(TEXT("taskId"), TaskId);
			J->SetStringField(TEXT("state"), TEXT("pending"));
			J->SetStringField(TEXT("endpoint"), Req->Endpoint);
			J->SetStringField(TEXT("note"), TEXT("Running in background. Poll /api/task-status?id=<taskId> for the result."));
			Response = JsonToString(J);
		}
		else
		{
			Response = ExecuteEndpoint(Req->Endpoint, Req->QueryParams, Req->Body);
		}

		// Send the response back via the HTTP callback (non-blocking)
		TUniquePtr<FHttpServerResponse> HttpResp = FHttpServerResponse::Create(
			Response, TEXT("application/json"));
		Req->OnComplete(MoveTemp(HttpResp));
	}

	// Run at most ONE pending background task per tick, after the HTTP response above so no
	// client ever waits on task work.
	FString TaskId;
	if (PendingTaskIds.Dequeue(TaskId))
	{
		TSharedPtr<FBackgroundTask> Task;
		{
			FScopeLock Lock(&TasksLock);
			if (TSharedPtr<FBackgroundTask>* Found = Tasks.Find(TaskId))
			{
				Task = *Found;
				Task->State = EBackgroundTaskState::Running;
				Task->StartedAt = FDateTime::UtcNow();
			}
		}
		if (Task.IsValid())
		{
			bDidWork = true;
			// Executed OUTSIDE the lock — this can block for a long time (that's why it's a task).
			const FString Result = ExecuteEndpoint(Task->Endpoint, Task->QueryParams, Task->Body);
			FScopeLock Lock(&TasksLock);
			Task->ResultJson = Result;
			Task->State = EBackgroundTaskState::Done;
			Task->EndedAt = FDateTime::UtcNow();
		}
	}

	return bDidWork;
}

FString FBlueprintMCPServer::ExecuteEndpoint(const FString& Endpoint, const TMap<FString, FString>& QueryParams, const FString& Body)
{
	FString Response;
	if (FRequestHandler* Handler = HandlerMap.Find(Endpoint))
	{
		// Wrap mutation endpoints in an undo transaction so users can Ctrl+Z.
		// CLAUDE-NOTE: widget mutations are excluded — recompiling a Widget Blueprint creates
		// REINST_ objects whose WidgetTree refs in the transaction buffer keep the old World
		// alive, giving a fatal "World Leak" crash. Widget tools use snapshot/restore instead.
		const bool bIsMutation = MutationEndpoints.Contains(Endpoint);
		const bool bIsWidgetMutation = WidgetMutationEndpoints.Contains(Endpoint);
		const bool bUseTransaction = bIsMutation && !bIsWidgetMutation && GEditor != nullptr;
		if (bUseTransaction)
		{
			GEditor->BeginTransaction(FText::FromString(FString::Printf(TEXT("BlueprintMCP: %s"), *Endpoint)));
		}

		Response = (*Handler)(QueryParams, Body);

		// CLAUDE-NOTE: must mirror bUseTransaction exactly — gating End on bIsMutation alone would
		// call EndTransaction without a matching BeginTransaction for widget mutations.
		if (bUseTransaction)
		{
			GEditor->EndTransaction();
		}
	}
	else
	{
		Response = MakeErrorJson(FString::Printf(TEXT("Unknown endpoint: %s"), *Endpoint));
	}
	return Response;
}

FString FBlueprintMCPServer::HandleTaskStatus(const TMap<FString, FString>& Params)
{
	const FString* Id = Params.Find(TEXT("id"));
	if (!Id || Id->IsEmpty())
	{
		return MakeErrorJson(TEXT("'id' query parameter is required (from the taskId returned by an async request)."));
	}

	// Copy everything we need under the lock, build JSON outside it.
	FBackgroundTask Snapshot;
	bool bFound = false;
	int32 RetainedCount = 0;
	{
		FScopeLock Lock(&TasksLock);
		RetainedCount = Tasks.Num();
		if (const TSharedPtr<FBackgroundTask>* Found = Tasks.Find(*Id))
		{
			Snapshot = **Found;
			bFound = true;
		}
	}
	if (!bFound)
	{
		return MakeErrorJson(FString::Printf(
			TEXT("Unknown task id '%s' (%d tasks retained; completed tasks are evicted after %d)."),
			**Id, RetainedCount, MaxRetainedTasks));
	}

	TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
	J->SetBoolField(TEXT("success"), true);
	J->SetStringField(TEXT("taskId"), Snapshot.Id);
	J->SetStringField(TEXT("endpoint"), Snapshot.Endpoint);
	const TCHAR* StateStr =
		Snapshot.State == EBackgroundTaskState::Pending ? TEXT("pending") :
		Snapshot.State == EBackgroundTaskState::Running ? TEXT("running") : TEXT("done");
	J->SetStringField(TEXT("state"), StateStr);
	const FDateTime End = (Snapshot.State == EBackgroundTaskState::Done) ? Snapshot.EndedAt : FDateTime::UtcNow();
	J->SetNumberField(TEXT("elapsedSeconds"), (End - Snapshot.CreatedAt).GetTotalSeconds());
	if (Snapshot.State == EBackgroundTaskState::Done)
	{
		// The stored result is itself JSON — embed it as an object when it parses, raw otherwise.
		TSharedPtr<FJsonObject> ResultObj;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Snapshot.ResultJson);
		if (FJsonSerializer::Deserialize(Reader, ResultObj) && ResultObj.IsValid())
		{
			J->SetObjectField(TEXT("result"), ResultObj);
		}
		else
		{
			J->SetStringField(TEXT("resultText"), Snapshot.ResultJson);
		}
	}
	return JsonToString(J);
}

void FBlueprintMCPServer::RegisterHandlers()
{
	// Mutation endpoints — wrapped in undo transactions by ProcessOneRequest()
	MutationEndpoints = {
		TEXT("landscapeImportHeightmap"),
		TEXT("replaceFunctionCalls"),
		TEXT("changeVariableType"),
		TEXT("changeFunctionParamType"),
		TEXT("removeFunctionParameter"),
		TEXT("deleteAsset"),
		TEXT("connectPins"),
		TEXT("disconnectPin"),
		TEXT("refreshAllNodes"),
		TEXT("setPinDefault"),
		TEXT("moveNode"),
		TEXT("changeStructNodeType"),
		TEXT("deleteNode"),
		TEXT("duplicateNodes"),
		TEXT("addNode"),
		TEXT("setNodeComment"),
		TEXT("renameAsset"),
		TEXT("reparentBlueprint"),
		TEXT("setBlueprintDefault"),
		TEXT("createBlueprint"),
		TEXT("createGraph"),
		TEXT("deleteGraph"),
		TEXT("renameGraph"),
		TEXT("addVariable"),
		TEXT("removeVariable"),
		TEXT("setVariableMetadata"),
		TEXT("addInterface"),
		TEXT("removeInterface"),
		TEXT("addEventDispatcher"),
		TEXT("addFunctionParameter"),
		TEXT("addComponent"),
		TEXT("removeComponent"),
		TEXT("restoreGraph"),
		TEXT("createStruct"),
		TEXT("createEnum"),
		TEXT("addStructProperty"),
		TEXT("removeStructProperty"),
		TEXT("createMaterial"),
		TEXT("setMaterialProperty"),
		TEXT("addMaterialExpression"),
		TEXT("deleteMaterialExpression"),
		TEXT("connectMaterialPins"),
		TEXT("disconnectMaterialPin"),
		TEXT("setExpressionValue"),
		TEXT("moveMaterialExpression"),
		TEXT("setMaterialScalarDefault"),
		TEXT("createMaterialInstance"),
		TEXT("setMaterialInstanceParameter"),
		TEXT("reparentMaterialInstance"),
		TEXT("createMaterialFunction"),
		TEXT("restoreMaterialGraph"),
		TEXT("createAnimBlueprint"),
		TEXT("addAnimState"),
		TEXT("removeAnimState"),
		TEXT("addAnimTransition"),
		TEXT("setTransitionRule"),
		TEXT("addAnimNode"),
		TEXT("setAnimNodeProperties"),
		TEXT("addStateMachine"),
		TEXT("setStateAnimation"),
		TEXT("setMirrorTableRows"),
		TEXT("removeMirrorTableRows"),
		TEXT("createMirrorTable"),
		TEXT("setBlendProfile"),
		TEXT("duplicateGroomBinding"),
		TEXT("setGroomBindingTargetMesh"),
		TEXT("addSkeletonSocket"),
		TEXT("montageEdit"),
		TEXT("removeSkeletonSocket"),
		TEXT("copySkeletonSockets"),
		TEXT("rebuildGroomBindings"),
		TEXT("attachActor"),
		TEXT("detachActor"),
		TEXT("duplicateActor"),
		TEXT("renameActor"),
		TEXT("setActorTags"),
		TEXT("setViewportCamera"),
		TEXT("setViewMode"),
		TEXT("pieTeleportPlayer"),
		TEXT("loadSublevel"),
		TEXT("unloadSublevel"),
		TEXT("saveAll"),
		TEXT("setEditorSelection"),
		TEXT("clearSelection"),
		TEXT("setCVar"),
		TEXT("clearOutputLog"),
		TEXT("startPIE"),
		// CLAUDE-NOTE (2026-11-18): undo/redo must NOT be mutation endpoints. ExecuteEndpoint wraps
		// mutations in BeginTransaction/EndTransaction, so HandleUndo undid its own empty wrapper
		// ("Undone: BlueprintMCP: undo") and the user's last action stayed put (seen live in LevelUp).
		TEXT("addWidget"),
		TEXT("removeWidget"),
		TEXT("setWidgetProperty"),
		TEXT("moveWidget"),
		TEXT("createWidgetBlueprint"),
		TEXT("bindWidgetEvent"),
		TEXT("createDataTable"),
		TEXT("createCurveTable"),
		TEXT("createDataAsset"),
		// Level actor mutations
		// CLAUDE-NOTE: these four were hyphenated on feature/describe-exposure-flags, but this set
		// is matched against the DISPATCH KEY (see MutationEndpoints.Contains(Req->Endpoint)),
		// which is camelCase — so the hyphenated spellings silently never matched and these
		// mutations were never wrapped in an undo transaction. Corrected during the merge.
		TEXT("setActorTransform"),
		TEXT("setActorProperty"),
		TEXT("spawnActor"),
		TEXT("deleteActor"),
		// Lighting mutations — also what vision_mode keys off to attach a frame after the change.
		TEXT("spawnLight"),
		TEXT("setLightProperty"),
		TEXT("configurePostProcess"),
		TEXT("spawnSky"),
		// CLAUDE-NOTE: openLevel and newLevel are deliberately NOT here. Wrapping them in an undo
		// transaction would leave the transaction buffer holding references into a UWorld that the
		// level load has already torn down — the same "World Leak" failure documented above for
		// widget mutations, and not something Ctrl+Z could meaningfully undo anyway.
		// Niagara mutations (Tier 1)
		TEXT("createNiagaraSystem"),
		TEXT("createNiagaraEmitter"),
		TEXT("addEmitterToSystem"),
		// Niagara mutations (Tier 2)
		TEXT("addNiagaraModule"),
		TEXT("addNiagaraRenderer"),
		TEXT("setModuleInput"),
		TEXT("addUserParameter"),
		TEXT("setUserParameterDefault"),
		TEXT("setEmitterSimTarget"),
		TEXT("removeNiagaraRenderer"),
		TEXT("removeUserParameter"),
		TEXT("removeEmitterFromSystem"),
		TEXT("setRendererProperty"),
	};

	// Widget mutations that must NOT be wrapped in undo transactions.
	// Recompilation of Widget Blueprints creates REINST_ objects whose
	// WidgetTree refs in the TransBuffer prevent World GC → fatal crash.
	WidgetMutationEndpoints = {
		TEXT("addWidget"),
		TEXT("removeWidget"),
		TEXT("setWidgetProperty"),
		TEXT("moveWidget"),
		TEXT("createWidgetBlueprint"),
		TEXT("bindWidgetEvent"),
	};

	// GET handlers (use QueryParams, ignore Body)
	HandlerMap.Add(TEXT("blueprint"),         [this](const TMap<FString, FString>& P, const FString&) { return HandleGetBlueprint(P); });
	HandlerMap.Add(TEXT("graph"),             [this](const TMap<FString, FString>& P, const FString&) { return HandleGetGraph(P); });
	HandlerMap.Add(TEXT("search"),            [this](const TMap<FString, FString>& P, const FString&) { return HandleSearch(P); });
	HandlerMap.Add(TEXT("references"),        [this](const TMap<FString, FString>& P, const FString&) { return HandleFindReferences(P); });
	HandlerMap.Add(TEXT("testSave"),          [this](const TMap<FString, FString>& P, const FString&) { return HandleTestSave(P); });
	HandlerMap.Add(TEXT("searchByType"),      [this](const TMap<FString, FString>& P, const FString&) { return HandleSearchByType(P); });
	HandlerMap.Add(TEXT("skeleton"),          [this](const TMap<FString, FString>& P, const FString&) { return HandleGetSkeleton(P); });
	HandlerMap.Add(TEXT("addSkeletonSocket"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleAddSkeletonSocket(B); });
	HandlerMap.Add(TEXT("montageRead"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleMontageRead(B); });
	HandlerMap.Add(TEXT("montageEdit"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleMontageEdit(B); });
	HandlerMap.Add(TEXT("removeSkeletonSocket"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveSkeletonSocket(B); });
	HandlerMap.Add(TEXT("copySkeletonSockets"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleCopySkeletonSockets(B); });
	HandlerMap.Add(TEXT("rebuildGroomBindings"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRebuildGroomBindings(B); });

	// Rescan handler (game thread, no body needed)
	HandlerMap.Add(TEXT("rescan"), [this](const TMap<FString, FString>&, const FString&) { return HandleRescan(); });

	// POST handlers (use Body, ignore QueryParams)
	HandlerMap.Add(TEXT("replaceFunctionCalls"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleReplaceFunctionCalls(B); });
	HandlerMap.Add(TEXT("changeVariableType"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleChangeVariableType(B); });
	HandlerMap.Add(TEXT("changeFunctionParamType"), [this](const TMap<FString, FString>&, const FString& B) { return HandleChangeFunctionParamType(B); });
	HandlerMap.Add(TEXT("removeFunctionParameter"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveFunctionParameter(B); });
	HandlerMap.Add(TEXT("deleteAsset"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleDeleteAsset(B); });
	HandlerMap.Add(TEXT("connectPins"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleConnectPins(B); });
	HandlerMap.Add(TEXT("disconnectPin"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleDisconnectPin(B); });
	HandlerMap.Add(TEXT("refreshAllNodes"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleRefreshAllNodes(B); });
	HandlerMap.Add(TEXT("setPinDefault"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleSetPinDefault(B); });
	HandlerMap.Add(TEXT("moveNode"),               [this](const TMap<FString, FString>&, const FString& B) { return HandleMoveNode(B); });
	HandlerMap.Add(TEXT("getNodeComment"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleGetNodeComment(B); });
	HandlerMap.Add(TEXT("setNodeComment"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleSetNodeComment(B); });
	HandlerMap.Add(TEXT("getPinInfo"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleGetPinInfo(B); });
	HandlerMap.Add(TEXT("checkPinCompatibility"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleCheckPinCompatibility(B); });
	HandlerMap.Add(TEXT("listClasses"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleListClasses(B); });
	HandlerMap.Add(TEXT("listFunctions"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleListFunctions(B); });
	HandlerMap.Add(TEXT("listProperties"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleListProperties(B); });
	HandlerMap.Add(TEXT("changeStructNodeType"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleChangeStructNodeType(B); });
	HandlerMap.Add(TEXT("deleteNode"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleDeleteNode(B); });
	HandlerMap.Add(TEXT("duplicateNodes"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleDuplicateNodes(B); });
	HandlerMap.Add(TEXT("validateBlueprint"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleValidateBlueprint(B); });
	HandlerMap.Add(TEXT("validateAllBlueprints"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleValidateAllBlueprints(B); });
	HandlerMap.Add(TEXT("addNode"),                 [this](const TMap<FString, FString>&, const FString& B) { return HandleAddNode(B); });
	HandlerMap.Add(TEXT("buildGraph"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleBuildGraph(B); });
	// CLAUDE-NOTE: applyGraphSpec is deliberately NOT in MutationEndpoints: it runs its own transaction, because
	// it rolls back by undoing it, and an outer one would make that undo impossible.
	HandlerMap.Add(TEXT("graphSpec"),               [this](const TMap<FString, FString>& P, const FString&) { return HandleGetGraphSpec(P); });
	HandlerMap.Add(TEXT("applyGraphSpec"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleApplyGraphSpec(B); });
	// The two widget writers run their own transaction too.
	HandlerMap.Add(TEXT("widgetSpec"),               [this](const TMap<FString, FString>& P, const FString&) { return HandleGetWidgetSpec(P); });
	HandlerMap.Add(TEXT("applyWidgetSpec"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleApplyWidgetSpec(B); });
	HandlerMap.Add(TEXT("writeWidgetAnimation"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleWriteWidgetAnimation(B); });
	HandlerMap.Add(TEXT("widgetPreview"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleWidgetPreview(B); });
	HandlerMap.Add(TEXT("metaSoundNodes"),           [this](const TMap<FString, FString>& P, const FString&) { return HandleMetaSoundNodes(P); });
	HandlerMap.Add(TEXT("metaSoundSpec"),            [this](const TMap<FString, FString>& P, const FString&) { return HandleGetMetaSoundSpec(P); });
	HandlerMap.Add(TEXT("renderSound"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleRenderSound(B); });
	// Pack 4 (behavior trees, blackboards, tags, effects): they run their own transactions as well, after trying the edit on a copy.
	HandlerMap.Add(TEXT("behaviorTree"), [this](const TMap<FString, FString>& P, const FString&) { return HandleGetBehaviorTree(P); });
	HandlerMap.Add(TEXT("applyBehaviorTree"), [this](const TMap<FString, FString>&, const FString& B) { return HandleApplyBehaviorTree(B); });
	HandlerMap.Add(TEXT("behaviorTreeNodes"), [this](const TMap<FString, FString>& P, const FString&) { return HandleListBehaviorTreeNodes(P); });
	HandlerMap.Add(TEXT("blackboard"), [this](const TMap<FString, FString>&, const FString& B) { return HandleBlackboard(B); });
	HandlerMap.Add(TEXT("gameplayTags"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGameplayTags(B); });
	HandlerMap.Add(TEXT("projectSettings"), [this](const TMap<FString, FString>&, const FString& B) { return HandleProjectSettings(B); });
	HandlerMap.Add(TEXT("editEnum"), [this](const TMap<FString, FString>&, const FString& B) { return HandleEditEnum(B); });
	HandlerMap.Add(TEXT("physicsAsset"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePhysicsAsset(B); });
	HandlerMap.Add(TEXT("pieInput"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePieInput(B); });
	HandlerMap.Add(TEXT("gameplayAbility"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGameplayAbility(B); });
	HandlerMap.Add(TEXT("gameplayCue"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGameplayCue(B); });
	HandlerMap.Add(TEXT("editStruct"), [this](const TMap<FString, FString>&, const FString& B) { return HandleEditStruct(B); });
	HandlerMap.Add(TEXT("texturePixels"), [this](const TMap<FString, FString>&, const FString& B) { return HandleTexturePixels(B); });
	HandlerMap.Add(TEXT("envQuery"), [this](const TMap<FString, FString>&, const FString& B) { return HandleEnvQuery(B); });
	HandlerMap.Add(TEXT("gasInfo"), [this](const TMap<FString, FString>& P, const FString&) { return HandleGasInfo(P); });
	HandlerMap.Add(TEXT("gameplayEffect"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGameplayEffect(B); });
	HandlerMap.Add(TEXT("renameAsset"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleRenameAsset(B); });
	HandlerMap.Add(TEXT("reparentBlueprint"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleReparentBlueprint(B); });
	HandlerMap.Add(TEXT("setBlueprintDefault"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleSetBlueprintDefault(B); });
	HandlerMap.Add(TEXT("createBlueprint"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateBlueprint(B); });
	HandlerMap.Add(TEXT("createGraph"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateGraph(B); });
	HandlerMap.Add(TEXT("deleteGraph"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleDeleteGraph(B); });
	HandlerMap.Add(TEXT("renameGraph"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleRenameGraph(B); });
	HandlerMap.Add(TEXT("addVariable"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleAddVariable(B); });
	HandlerMap.Add(TEXT("removeVariable"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveVariable(B); });
	HandlerMap.Add(TEXT("setVariableMetadata"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleSetVariableMetadata(B); });
	HandlerMap.Add(TEXT("addInterface"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleAddInterface(B); });
	HandlerMap.Add(TEXT("removeInterface"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveInterface(B); });
	HandlerMap.Add(TEXT("listInterfaces"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleListInterfaces(B); });
	HandlerMap.Add(TEXT("addEventDispatcher"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleAddEventDispatcher(B); });
	HandlerMap.Add(TEXT("listEventDispatchers"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleListEventDispatchers(B); });
	HandlerMap.Add(TEXT("addFunctionParameter"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleAddFunctionParameter(B); });
	HandlerMap.Add(TEXT("addComponent"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleAddComponent(B); });
	HandlerMap.Add(TEXT("removeComponent"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveComponent(B); });
	HandlerMap.Add(TEXT("listComponents"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleListComponents(B); });
	HandlerMap.Add(TEXT("snapshotGraph"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleSnapshotGraph(B); });
	HandlerMap.Add(TEXT("diffGraph"),               [this](const TMap<FString, FString>&, const FString& B) { return HandleDiffGraph(B); });
	HandlerMap.Add(TEXT("restoreGraph"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleRestoreGraph(B); });
	HandlerMap.Add(TEXT("findDisconnectedPins"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleFindDisconnectedPins(B); });
	HandlerMap.Add(TEXT("analyzeRebuildImpact"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleAnalyzeRebuildImpact(B); });
	HandlerMap.Add(TEXT("diffBlueprints"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleDiffBlueprints(B); });
	HandlerMap.Add(TEXT("createStruct"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateStruct(B); });
	HandlerMap.Add(TEXT("createEnum"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateEnum(B); });
	HandlerMap.Add(TEXT("addStructProperty"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleAddStructProperty(B); });
	HandlerMap.Add(TEXT("removeStructProperty"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveStructProperty(B); });

	// Material GET handlers
	HandlerMap.Add(TEXT("getMaterial"),             [this](const TMap<FString, FString>& P, const FString&) { return HandleGetMaterial(P); });
	HandlerMap.Add(TEXT("getMaterialGraph"),        [this](const TMap<FString, FString>& P, const FString&) { return HandleGetMaterialGraph(P); });
	HandlerMap.Add(TEXT("searchMaterials"),         [this](const TMap<FString, FString>& P, const FString&) { return HandleSearchMaterials(P); });
	HandlerMap.Add(TEXT("getMaterialInstanceParams"), [this](const TMap<FString, FString>& P, const FString&) { return HandleGetMaterialInstanceParameters(P); });
	HandlerMap.Add(TEXT("getMaterialFunction"),     [this](const TMap<FString, FString>& P, const FString&) { return HandleGetMaterialFunction(P); });

	// Material POST handlers
	HandlerMap.Add(TEXT("describeMaterial"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleDescribeMaterial(B); });
	HandlerMap.Add(TEXT("findMaterialReferences"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleFindMaterialReferences(B); });
	HandlerMap.Add(TEXT("createMaterial"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateMaterial(B); });
	HandlerMap.Add(TEXT("setMaterialProperty"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleSetMaterialProperty(B); });
	HandlerMap.Add(TEXT("addMaterialExpression"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleAddMaterialExpression(B); });
	HandlerMap.Add(TEXT("deleteMaterialExpression"),[this](const TMap<FString, FString>&, const FString& B) { return HandleDeleteMaterialExpression(B); });
	HandlerMap.Add(TEXT("connectMaterialPins"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleConnectMaterialPins(B); });
	HandlerMap.Add(TEXT("disconnectMaterialPin"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleDisconnectMaterialPin(B); });
	HandlerMap.Add(TEXT("setExpressionValue"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleSetExpressionValue(B); });
	HandlerMap.Add(TEXT("moveMaterialExpression"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleMoveMaterialExpression(B); });
	HandlerMap.Add(TEXT("setMaterialScalarDefault"),[this](const TMap<FString, FString>&, const FString& B) { return HandleSetMaterialScalarDefault(B); });
	HandlerMap.Add(TEXT("resetTransactionBuffer"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleResetTransactionBuffer(B); });
	HandlerMap.Add(TEXT("createMaterialInstance"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateMaterialInstance(B); });
	HandlerMap.Add(TEXT("setMaterialInstanceParameter"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetMaterialInstanceParameter(B); });
	HandlerMap.Add(TEXT("reparentMaterialInstance"),[this](const TMap<FString, FString>&, const FString& B) { return HandleReparentMaterialInstance(B); });
	HandlerMap.Add(TEXT("createMaterialFunction"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateMaterialFunction(B); });
	HandlerMap.Add(TEXT("snapshotMaterialGraph"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleSnapshotMaterialGraph(B); });
	HandlerMap.Add(TEXT("diffMaterialGraph"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleDiffMaterialGraph(B); });
	HandlerMap.Add(TEXT("restoreMaterialGraph"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleRestoreMaterialGraph(B); });
	HandlerMap.Add(TEXT("validateMaterial"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleValidateMaterial(B); });

	// Animation Blueprint handlers
	HandlerMap.Add(TEXT("createAnimBlueprint"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateAnimBlueprint(B); });
	HandlerMap.Add(TEXT("addAnimState"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleAddAnimState(B); });
	HandlerMap.Add(TEXT("removeAnimState"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveAnimState(B); });
	HandlerMap.Add(TEXT("addAnimTransition"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleAddAnimTransition(B); });
	HandlerMap.Add(TEXT("setTransitionRule"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleSetTransitionRule(B); });
	HandlerMap.Add(TEXT("addAnimNode"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleAddAnimNode(B); });
	HandlerMap.Add(TEXT("setAnimNodeProperties"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleSetAnimNodeProperties(B); });
	HandlerMap.Add(TEXT("addStateMachine"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleAddStateMachine(B); });
	HandlerMap.Add(TEXT("setStateAnimation"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleSetStateAnimation(B); });
	HandlerMap.Add(TEXT("listMirrorTableRows"),     [this](const TMap<FString, FString>&, const FString& B) { return HandleListMirrorTableRows(B); });
	HandlerMap.Add(TEXT("setMirrorTableRows"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleSetMirrorTableRows(B); });
	HandlerMap.Add(TEXT("createMirrorTable"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateMirrorTable(B); });
	HandlerMap.Add(TEXT("setBlendProfile"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleSetBlendProfile(B); });
	HandlerMap.Add(TEXT("removeMirrorTableRows"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveMirrorTableRows(B); });
	HandlerMap.Add(TEXT("listAnimSlots"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleListAnimSlots(B); });
	HandlerMap.Add(TEXT("listSyncGroups"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleListSyncGroups(B); });
	HandlerMap.Add(TEXT("createBlendSpace"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateBlendSpace(B); });
	HandlerMap.Add(TEXT("setBlendSpaceSamples"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleSetBlendSpaceSamples(B); });
	HandlerMap.Add(TEXT("setStateBlendSpace"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleSetStateBlendSpace(B); });

	// Groom Binding asset tools
	HandlerMap.Add(TEXT("listGroomBindings"),          [this](const TMap<FString, FString>& P, const FString&) { return HandleListGroomBindings(P); });
	HandlerMap.Add(TEXT("duplicateGroomBinding"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleDuplicateGroomBinding(B); });
	HandlerMap.Add(TEXT("setGroomBindingTargetMesh"),  [this](const TMap<FString, FString>&, const FString& B) { return HandleSetGroomBindingTargetMesh(B); });

	// Console command execution
	HandlerMap.Add(TEXT("exec"),                    [this](const TMap<FString, FString>&, const FString& B) { return HandleExecCommand(B); });
	HandlerMap.Add(TEXT("runPython"),               [this](const TMap<FString, FString>&, const FString& B) { return HandleRunPython(B); });
	// PCG graph authoring (see BlueprintMCPHandlers_PCG.cpp)
	HandlerMap.Add(TEXT("pcgAddUserParam"),         [this](const TMap<FString, FString>&, const FString& B) { return HandlePcgAddUserParam(B); });
	HandlerMap.Add(TEXT("pcgListUserParams"),       [this](const TMap<FString, FString>&, const FString& B) { return HandlePcgListUserParams(B); });
	HandlerMap.Add(TEXT("pcgRemoveUserParam"),      [this](const TMap<FString, FString>&, const FString& B) { return HandlePcgRemoveUserParam(B); });
	HandlerMap.Add(TEXT("pcgSetUserParam"),         [this](const TMap<FString, FString>&, const FString& B) { return HandlePcgSetUserParam(B); });
	HandlerMap.Add(TEXT("pcgBindOverride"),         [this](const TMap<FString, FString>&, const FString& B) { return HandlePcgBindOverride(B); });

	// Viewport screenshots
	HandlerMap.Add(TEXT("takeScreenshot"),          [this](const TMap<FString, FString>&, const FString& B) { return HandleTakeScreenshot(B); });
	HandlerMap.Add(TEXT("captureView"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleCaptureView(B); });
	HandlerMap.Add(TEXT("takeHighResScreenshot"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleTakeHighResScreenshot(B); });
	HandlerMap.Add(TEXT("viewportCapture"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleViewportCapture(B); });
	HandlerMap.Add(TEXT("sceneDigest"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleSceneDigest(B); });
	HandlerMap.Add(TEXT("listLights"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleListLights(B); });
	HandlerMap.Add(TEXT("spawnLight"),              [this](const TMap<FString, FString>&, const FString& B) { return HandleSpawnLight(B); });
	HandlerMap.Add(TEXT("setLightProperty"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleSetLightProperty(B); });
	HandlerMap.Add(TEXT("getRendererState"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleGetRendererState(B); });
	HandlerMap.Add(TEXT("setRendererMode"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleSetRendererMode(B); });
	HandlerMap.Add(TEXT("configurePostProcess"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleConfigurePostProcess(B); });
	HandlerMap.Add(TEXT("spawnSky"),                [this](const TMap<FString, FString>&, const FString& B) { return HandleSpawnSky(B); });
	HandlerMap.Add(TEXT("validateLighting"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleValidateLighting(B); });
	HandlerMap.Add(TEXT("openLevel"),               [this](const TMap<FString, FString>&, const FString& B) { return HandleOpenLevel(B); });
	HandlerMap.Add(TEXT("newLevel"),                [this](const TMap<FString, FString>&, const FString& B) { return HandleNewLevel(B); });

	// PIE control
	HandlerMap.Add(TEXT("startPie"),                [this](const TMap<FString, FString>&, const FString& B) { return HandleStartPIE(B); });
	HandlerMap.Add(TEXT("stopPie"),                 [this](const TMap<FString, FString>&, const FString& B) { return HandleStopPIE(B); });
	HandlerMap.Add(TEXT("isPieRunning"),            [this](const TMap<FString, FString>&, const FString& B) { return HandleIsPIERunning(B); });

	// CLAUDE-NOTE: dispatch entries paired with the BindRoute block in Start(). See the note
	// there -- these handlers existed but were unreachable until both halves were registered.
	HandlerMap.Add(TEXT("actorProperties"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetActorProperties(P, B); });
	HandlerMap.Add(TEXT("addWidget"), [this](const TMap<FString, FString>&, const FString& B) { return HandleAddWidget(B); });
	HandlerMap.Add(TEXT("attachActor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleAttachActor(B); });
	HandlerMap.Add(TEXT("beginTransaction"), [this](const TMap<FString, FString>&, const FString& B) { return HandleBeginTransaction(B); });
	HandlerMap.Add(TEXT("bindWidgetEvent"), [this](const TMap<FString, FString>&, const FString& B) { return HandleBindWidgetEvent(B); });
	HandlerMap.Add(TEXT("clearOutputLog"), [this](const TMap<FString, FString>&, const FString& B) { return HandleClearOutputLog(B); });
	HandlerMap.Add(TEXT("clearSelection"), [this](const TMap<FString, FString>&, const FString& B) { return HandleClearSelection(B); });
	HandlerMap.Add(TEXT("uiFind"), [this](const TMap<FString, FString>&, const FString& B) { return HandleUIFind(B); });
	HandlerMap.Add(TEXT("uiClick"), [this](const TMap<FString, FString>&, const FString& B) { return HandleUIClick(B); });
	HandlerMap.Add(TEXT("uiSetText"), [this](const TMap<FString, FString>&, const FString& B) { return HandleUISetText(B); });
	HandlerMap.Add(TEXT("createCurveTable"), [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateCurveTable(B); });
	HandlerMap.Add(TEXT("createDataAsset"), [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateDataAsset(B); });
	HandlerMap.Add(TEXT("createDataTable"), [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateDataTable(B); });
	HandlerMap.Add(TEXT("createWidgetBlueprint"), [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateWidgetBlueprint(B); });
	HandlerMap.Add(TEXT("currentLevel"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetCurrentLevel(P, B); });
	HandlerMap.Add(TEXT("deleteActor"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleDeleteActor(P, B); });
	HandlerMap.Add(TEXT("detachActor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleDetachActor(B); });
	HandlerMap.Add(TEXT("duplicateActor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleDuplicateActor(B); });
	HandlerMap.Add(TEXT("editorNotification"), [this](const TMap<FString, FString>&, const FString& B) { return HandleEditorNotification(B); });
	HandlerMap.Add(TEXT("endTransaction"), [this](const TMap<FString, FString>&, const FString& B) { return HandleEndTransaction(B); });
	HandlerMap.Add(TEXT("findActorsByClass"), [this](const TMap<FString, FString>&, const FString& B) { return HandleFindActorsByClass(B); });
	HandlerMap.Add(TEXT("findActorsByTag"), [this](const TMap<FString, FString>&, const FString& B) { return HandleFindActorsByTag(B); });
	HandlerMap.Add(TEXT("findActorsInRadius"), [this](const TMap<FString, FString>&, const FString& B) { return HandleFindActorsInRadius(B); });
	HandlerMap.Add(TEXT("focusActor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleFocusActor(B); });
	HandlerMap.Add(TEXT("getActorBounds"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetActorBounds(B); });
	HandlerMap.Add(TEXT("getCvar"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetCVar(B); });
	HandlerMap.Add(TEXT("getDirtyPackages"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetDirtyPackages(B); });
	HandlerMap.Add(TEXT("getFrameTiming"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetFrameTiming(B); });
	HandlerMap.Add(TEXT("getEditorSelection"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetEditorSelection(B); });
	HandlerMap.Add(TEXT("getLevelInfo"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetLevelInfo(B); });
	HandlerMap.Add(TEXT("getOutputLog"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetOutputLog(B); });
	HandlerMap.Add(TEXT("getViewportCamera"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetViewportCamera(B); });
	HandlerMap.Add(TEXT("getWidgetProperties"), [this](const TMap<FString, FString>&, const FString& B) { return HandleGetWidgetProperties(B); });
	HandlerMap.Add(TEXT("listActors"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleListActors(P, B); });
	HandlerMap.Add(TEXT("listCvars"), [this](const TMap<FString, FString>&, const FString& B) { return HandleListCVars(B); });
	HandlerMap.Add(TEXT("listSublevels"), [this](const TMap<FString, FString>&, const FString& B) { return HandleListSublevels(B); });
	HandlerMap.Add(TEXT("listWidgetTree"), [this](const TMap<FString, FString>&, const FString& B) { return HandleListWidgetTree(B); });
	HandlerMap.Add(TEXT("loadSublevel"), [this](const TMap<FString, FString>&, const FString& B) { return HandleLoadSublevel(B); });
	HandlerMap.Add(TEXT("moveWidget"), [this](const TMap<FString, FString>&, const FString& B) { return HandleMoveWidget(B); });
	HandlerMap.Add(TEXT("navigateContentBrowser"), [this](const TMap<FString, FString>&, const FString& B) { return HandleNavigateContentBrowser(B); });
	HandlerMap.Add(TEXT("openAssetEditor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleOpenAssetEditor(B); });
	HandlerMap.Add(TEXT("pieGetPlayerTransform"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePIEGetPlayerTransform(B); });
	HandlerMap.Add(TEXT("piePause"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePIEPause(B); });
	HandlerMap.Add(TEXT("pieQueryActors"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePIEQueryActors(B); });
	HandlerMap.Add(TEXT("pieTeleportPlayer"), [this](const TMap<FString, FString>&, const FString& B) { return HandlePIETeleportPlayer(B); });
	HandlerMap.Add(TEXT("raycast"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRaycast(B); });
	HandlerMap.Add(TEXT("redo"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRedo(B); });
	HandlerMap.Add(TEXT("removeWidget"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveWidget(B); });
	HandlerMap.Add(TEXT("renameActor"), [this](const TMap<FString, FString>&, const FString& B) { return HandleRenameActor(B); });
	HandlerMap.Add(TEXT("saveAll"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSaveAll(B); });
	HandlerMap.Add(TEXT("screenshotGraph"), [this](const TMap<FString, FString>&, const FString& B) { return HandleScreenshotGraph(B); });
	HandlerMap.Add(TEXT("selectedActors"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetSelectedActors(P, B); });
	HandlerMap.Add(TEXT("setActorMobility"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetActorMobility(B); });
	HandlerMap.Add(TEXT("setActorPhysics"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetActorPhysics(B); });
	HandlerMap.Add(TEXT("setActorProperty"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleSetActorProperty(P, B); });
	HandlerMap.Add(TEXT("setActorTags"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetActorTags(B); });
	HandlerMap.Add(TEXT("setActorTransform"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleSetActorTransform(P, B); });
	HandlerMap.Add(TEXT("setActorVisibility"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetActorVisibility(B); });
	HandlerMap.Add(TEXT("setCvar"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetCVar(B); });
	HandlerMap.Add(TEXT("landscapeImportHeightmap"), [this](const TMap<FString, FString>&, const FString& B) { return HandleLandscapeImportHeightmap(B); });
	HandlerMap.Add(TEXT("landscapeExportHeightmap"), [this](const TMap<FString, FString>&, const FString& B) { return HandleLandscapeExportHeightmap(B); });
	HandlerMap.Add(TEXT("setEditorSelection"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetEditorSelection(B); });
	HandlerMap.Add(TEXT("setGameView"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetGameView(B); });
	HandlerMap.Add(TEXT("setRealtimeRendering"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetRealtimeRendering(B); });
	HandlerMap.Add(TEXT("setShowFlags"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetShowFlags(B); });
	HandlerMap.Add(TEXT("setViewMode"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetViewMode(B); });
	HandlerMap.Add(TEXT("setViewportCamera"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetViewportCamera(B); });
	HandlerMap.Add(TEXT("setViewportType"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetViewportType(B); });
	HandlerMap.Add(TEXT("setWidgetProperty"), [this](const TMap<FString, FString>&, const FString& B) { return HandleSetWidgetProperty(B); });
	HandlerMap.Add(TEXT("spawnActor"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleSpawnActor(P, B); });
	HandlerMap.Add(TEXT("undo"), [this](const TMap<FString, FString>&, const FString& B) { return HandleUndo(B); });
	HandlerMap.Add(TEXT("unloadSublevel"), [this](const TMap<FString, FString>&, const FString& B) { return HandleUnloadSublevel(B); });
	// Widget Blueprint handlers

	// Niagara handlers (Tier 1)
	HandlerMap.Add(TEXT("createNiagaraSystem"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateNiagaraSystem(B); });
	HandlerMap.Add(TEXT("createNiagaraEmitter"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleCreateNiagaraEmitter(B); });
	HandlerMap.Add(TEXT("addEmitterToSystem"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleAddEmitterToSystem(B); });
	HandlerMap.Add(TEXT("listNiagaraSystems"),         [this](const TMap<FString, FString>& P, const FString&) { return HandleListNiagaraSystems(P); });
	HandlerMap.Add(TEXT("getNiagaraSystemSummary"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleGetNiagaraSystemSummary(B); });
	HandlerMap.Add(TEXT("getNiagaraEmitterSummary"),   [this](const TMap<FString, FString>&, const FString& B) { return HandleGetNiagaraEmitterSummary(B); });

	// Niagara handlers (Tier 2)
	HandlerMap.Add(TEXT("addNiagaraModule"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleAddNiagaraModule(B); });
	HandlerMap.Add(TEXT("addNiagaraRenderer"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleAddNiagaraRenderer(B); });
	HandlerMap.Add(TEXT("setModuleInput"),             [this](const TMap<FString, FString>&, const FString& B) { return HandleSetModuleInput(B); });
	HandlerMap.Add(TEXT("setSystemModuleInput"),       [this](const TMap<FString, FString>&, const FString& B) { return HandleSetSystemModuleInput(B); });
	HandlerMap.Add(TEXT("addUserParameter"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleAddUserParameter(B); });
	HandlerMap.Add(TEXT("setUserParameterDefault"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleSetUserParameterDefault(B); });
	HandlerMap.Add(TEXT("listModuleLibrary"),          [this](const TMap<FString, FString>& P, const FString&) { return HandleListModuleLibrary(P); });
	HandlerMap.Add(TEXT("setEmitterSimTarget"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleSetEmitterSimTarget(B); });
	HandlerMap.Add(TEXT("removeNiagaraRenderer"),      [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveNiagaraRenderer(B); });
	HandlerMap.Add(TEXT("removeUserParameter"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveUserParameter(B); });
	HandlerMap.Add(TEXT("removeEmitterFromSystem"),    [this](const TMap<FString, FString>&, const FString& B) { return HandleRemoveEmitterFromSystem(B); });
	HandlerMap.Add(TEXT("listEmitterModules"),         [this](const TMap<FString, FString>&, const FString& B) { return HandleListEmitterModules(B); });
	HandlerMap.Add(TEXT("listModuleInputs"),           [this](const TMap<FString, FString>&, const FString& B) { return HandleListModuleInputs(B); });
	HandlerMap.Add(TEXT("setRendererProperty"),        [this](const TMap<FString, FString>&, const FString& B) { return HandleSetRendererProperty(B); });

	// Level actor handlers
	HandlerMap.Add(TEXT("current-level"),       [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetCurrentLevel(P, B); });
	HandlerMap.Add(TEXT("list-actors"),         [this](const TMap<FString, FString>& P, const FString& B) { return HandleListActors(P, B); });
	HandlerMap.Add(TEXT("actor-properties"),    [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetActorProperties(P, B); });
	HandlerMap.Add(TEXT("selected-actors"),     [this](const TMap<FString, FString>& P, const FString& B) { return HandleGetSelectedActors(P, B); });
	HandlerMap.Add(TEXT("set-actor-transform"), [this](const TMap<FString, FString>& P, const FString& B) { return HandleSetActorTransform(P, B); });
	HandlerMap.Add(TEXT("set-actor-property"),  [this](const TMap<FString, FString>& P, const FString& B) { return HandleSetActorProperty(P, B); });
	HandlerMap.Add(TEXT("spawn-actor"),         [this](const TMap<FString, FString>& P, const FString& B) { return HandleSpawnActor(P, B); });
	HandlerMap.Add(TEXT("delete-actor"),        [this](const TMap<FString, FString>& P, const FString& B) { return HandleDeleteActor(P, B); });

	// CLAUDE-NOTE: external endpoints go in LAST and deliberately do not overwrite a built-in key —
	// an optional plugin must never be able to shadow a core tool. RegisterExternalEndpoint already
	// rejects duplicates among externals; this guards against an external colliding with a built-in.
	for (const FExternalEndpoint& Ext : GetExternalEndpoints())
	{
		if (HandlerMap.Contains(Ext.EndpointKey))
		{
			UE_LOG(LogTemp, Error,
				TEXT("BlueprintMCP: external endpoint key '%s' collides with a built-in handler; ignoring."),
				*Ext.EndpointKey);
			continue;
		}

		HandlerMap.Add(Ext.EndpointKey,
			[Handler = Ext.Handler](const TMap<FString, FString>& /*P*/, const FString& B) { return Handler(B); });

		if (Ext.bIsMutation)
		{
			MutationEndpoints.Add(Ext.EndpointKey);
		}
	}
}

// ============================================================
// HandleRescan — refresh cached asset lists from asset registry
// ============================================================

FString FBlueprintMCPServer::HandleRescan()
{
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Rescanning asset registry..."));

	FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	ARM.Get().SearchAllAssets(true);

	int32 OldBP = AllBlueprintAssets.Num();
	int32 OldMap = AllMapAssets.Num();
	int32 OldMat = AllMaterialAssets.Num();
	int32 OldMI = AllMaterialInstanceAssets.Num();
	int32 OldMF = AllMaterialFunctionAssets.Num();

	AllBlueprintAssets.Empty();
	AllMapAssets.Empty();
	AllMaterialAssets.Empty();
	AllMaterialInstanceAssets.Empty();
	AllMaterialFunctionAssets.Empty();

	ARM.Get().GetAssetsByClass(UBlueprint::StaticClass()->GetClassPathName(), AllBlueprintAssets, true);
	ARM.Get().GetAssetsByClass(UWorld::StaticClass()->GetClassPathName(), AllMapAssets, false);
	ARM.Get().GetAssetsByClass(UMaterial::StaticClass()->GetClassPathName(), AllMaterialAssets, false);
	ARM.Get().GetAssetsByClass(UMaterialInstanceConstant::StaticClass()->GetClassPathName(), AllMaterialInstanceAssets, false);
	ARM.Get().GetAssetsByClass(UMaterialFunction::StaticClass()->GetClassPathName(), AllMaterialFunctionAssets, false);

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Rescan complete — BP %d→%d, Map %d→%d, Mat %d→%d, MI %d→%d, MF %d→%d"),
		OldBP, AllBlueprintAssets.Num(),
		OldMap, AllMapAssets.Num(),
		OldMat, AllMaterialAssets.Num(),
		OldMI, AllMaterialInstanceAssets.Num(),
		OldMF, AllMaterialFunctionAssets.Num());

	TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
	J->SetStringField(TEXT("status"), TEXT("ok"));
	J->SetNumberField(TEXT("blueprintCount"), AllBlueprintAssets.Num());
	J->SetNumberField(TEXT("mapCount"), AllMapAssets.Num());
	J->SetNumberField(TEXT("materialCount"), AllMaterialAssets.Num());
	J->SetNumberField(TEXT("materialInstanceCount"), AllMaterialInstanceAssets.Num());
	J->SetNumberField(TEXT("materialFunctionCount"), AllMaterialFunctionAssets.Num());

	TSharedRef<FJsonObject> Delta = MakeShared<FJsonObject>();
	Delta->SetNumberField(TEXT("blueprints"), AllBlueprintAssets.Num() - OldBP);
	Delta->SetNumberField(TEXT("maps"), AllMapAssets.Num() - OldMap);
	Delta->SetNumberField(TEXT("materials"), AllMaterialAssets.Num() - OldMat);
	Delta->SetNumberField(TEXT("materialInstances"), AllMaterialInstanceAssets.Num() - OldMI);
	Delta->SetNumberField(TEXT("materialFunctions"), AllMaterialFunctionAssets.Num() - OldMF);
	J->SetObjectField(TEXT("delta"), Delta);

	return JsonToString(J);
}

// ============================================================
// SaveBlueprintPackage
// ============================================================

bool FBlueprintMCPServer::SaveBlueprintPackage(UBlueprint* BP)
{
	UPackage* Package = BP->GetPackage();
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: SaveBlueprintPackage — begin for '%s'"), *BP->GetName());

	// 1. Build absolute package filename — use .umap for map packages, .uasset otherwise
	FString PackageExtension = Package->ContainsMap()
		? FPackageName::GetMapPackageExtension()
		: FPackageName::GetAssetPackageExtension();
	FString PackageFilename = FPackageName::LongPackageNameToFilename(
		Package->GetName(), PackageExtension);
	PackageFilename = FPaths::ConvertRelativePathToFull(PackageFilename);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Save target: %s"), *PackageFilename);

	// 2. Phase 1: Try explicit compilation (same flags as UCompileAllBlueprintsCommandlet)
	bool bCompiled = false;
	{
		EBlueprintCompileOptions CompileOpts =
			EBlueprintCompileOptions::SkipSave |
			EBlueprintCompileOptions::BatchCompile |
			EBlueprintCompileOptions::SkipGarbageCollection |
			EBlueprintCompileOptions::SkipFiBSearchMetaUpdate;

		UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Phase 1: Attempting explicit compilation..."));

#if PLATFORM_WINDOWS
		int32 CompileResult = TryCompileBlueprintSEH(BP, CompileOpts);
		if (CompileResult == 0)
		{
			bCompiled = (BP->Status == BS_UpToDate);
			UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Compilation %s (status=%d)"),
				bCompiled ? TEXT("succeeded") : TEXT("completed with warnings"), (int32)BP->Status);
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP:   Compilation crashed (SEH), proceeding uncompiled"));
		}
#else
		FKismetEditorUtilities::CompileBlueprint(BP, CompileOpts, nullptr);
		bCompiled = (BP->Status == BS_UpToDate);
#endif
	}

	// 3. Phase 2: Set guards for save
	uint8 OldRegen = BP->bIsRegeneratingOnLoad;
	BP->bIsRegeneratingOnLoad = true;

	EBlueprintStatus OldStatus = (EBlueprintStatus)(uint8)BP->Status;
	if (!bCompiled)
	{
		// Tell PreSave the BP is up-to-date so it doesn't try to compile
		BP->Status = BS_UpToDate;
	}

	// 4. Check out via source control if a provider is active for this project (github.com/mirno-ehf/ue5-mcp#88,
	// #66 — MCP saves previously bypassed source control entirely, so edits never showed up in
	// `p4 opened` and could be silently excluded at submit time). CheckOutFile no-ops safely when
	// no provider is configured (VerifySourceControl() returns before touching the network), so
	// this is unconditional and doesn't affect non-source-control projects.
	if (USourceControlHelpers::IsEnabled())
	{
		USourceControlHelpers::CheckOutFile(PackageFilename, /*bSilent=*/true);
	}
	// Clear read-only attribute if present — kept as a fallback safety net (checkout succeeded but
	// didn't clear the OS bit, provider is flaky, or LFS/read-only for another reason).
	if (FPlatformFileManager::Get().GetPlatformFile().IsReadOnly(*PackageFilename))
	{
		UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Clearing read-only attribute on %s"), *PackageFilename);
		FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*PackageFilename, false);
	}

	// 5. Phase 3: Save with SAVE_NoError + SEH protection
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	SaveArgs.SaveFlags = SAVE_NoError;

	// For level blueprints (map packages), the base object should be the UWorld, not the BP
	bool bIsMapPackage = Package->ContainsMap();
	UObject* BaseObject = BP;
	if (bIsMapPackage)
	{
		// Find the UWorld in this package — it's the actual asset for .umap files
		UWorld* World = FindObject<UWorld>(Package, *Package->GetName().Mid(Package->GetName().Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd) + 1));
		if (!World)
		{
			// Fallback: iterate the package to find any UWorld
			ForEachObjectWithPackage(Package, [&World](UObject* Obj) {
				if (UWorld* W = Cast<UWorld>(Obj))
				{
					World = W;
					return false; // stop
				}
				return true; // continue
			});
		}
		if (World)
		{
			BaseObject = World;
			UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Map package detected — saving UWorld '%s'"), *World->GetName());
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP:   Map package detected but no UWorld found — saving with BP as base"));
		}
	}

	ESavePackageResult SaveResult = ESavePackageResult::Error;

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP:   Phase 3: Calling UPackage::Save (compiled=%s, isMap=%s)..."),
		bCompiled ? TEXT("yes") : TEXT("no"), bIsMapPackage ? TEXT("yes") : TEXT("no"));

#if PLATFORM_WINDOWS
	int32 SEHCode = TrySavePackageSEH(Package, BaseObject, *PackageFilename, &SaveArgs, &SaveResult);
	if (SEHCode != 0)
	{
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP:   UPackage::Save CRASHED (SEH exception caught)"));
	}
#else
	FSavePackageResultStruct Result = UPackage::Save(Package, BaseObject, *PackageFilename, SaveArgs);
	SaveResult = Result.Result;
#endif

	// 6. Restore guards
	BP->bIsRegeneratingOnLoad = OldRegen;
	if (!bCompiled)
	{
		BP->Status = (TEnumAsByte<EBlueprintStatus>)OldStatus;
	}

	bool bSuccess = (SaveResult == ESavePackageResult::Success);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: SaveBlueprintPackage — %s for '%s' (compiled=%s, result=%d)"),
		bSuccess ? TEXT("SUCCEEDED") : TEXT("FAILED"),
		*BP->GetName(), bCompiled ? TEXT("yes") : TEXT("no"), (int32)SaveResult);

	return bSuccess;
}

// ============================================================
// Blueprint serialization (graphs / nodes / pins)
// ============================================================

TSharedRef<FJsonObject> FBlueprintMCPServer::SerializeBlueprint(UBlueprint* BP)
{
	TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
	J->SetStringField(TEXT("name"), BP->GetName());
	J->SetStringField(TEXT("path"), BP->GetPackage()->GetName());
	J->SetStringField(TEXT("parentClass"), BP->ParentClass ? BP->ParentClass->GetName() : TEXT("None"));
	J->SetStringField(TEXT("blueprintType"),
		StaticEnum<EBlueprintType>()->GetNameStringByValue((int64)BP->BlueprintType));

	// Animation Blueprint detection
	if (UAnimBlueprint* AnimBP = Cast<UAnimBlueprint>(BP))
	{
		J->SetBoolField(TEXT("isAnimBlueprint"), true);
		if (AnimBP->TargetSkeleton)
		{
			J->SetStringField(TEXT("targetSkeleton"), AnimBP->TargetSkeleton->GetName());
			J->SetStringField(TEXT("targetSkeletonPath"), AnimBP->TargetSkeleton->GetPathName());
		}
	}

	// Variables
	TArray<TSharedPtr<FJsonValue>> Vars;
	for (const FBPVariableDescription& V : BP->NewVariables)
	{
		TSharedRef<FJsonObject> VJ = MakeShared<FJsonObject>();
		VJ->SetStringField(TEXT("name"), V.VarName.ToString());
		VJ->SetStringField(TEXT("type"), V.VarType.PinCategory.ToString());
		if (V.VarType.PinSubCategoryObject.IsValid())
			VJ->SetStringField(TEXT("subtype"), V.VarType.PinSubCategoryObject->GetName());
		VJ->SetBoolField(TEXT("isArray"), V.VarType.IsArray());
		VJ->SetBoolField(TEXT("isSet"), V.VarType.IsSet());
		VJ->SetBoolField(TEXT("isMap"), V.VarType.IsMap());
		VJ->SetStringField(TEXT("category"), V.Category.ToString());
		VJ->SetStringField(TEXT("defaultValue"), V.DefaultValue);
		// CLAUDE-NOTE: Emit exposure flags from PropertyFlags so consumers can tell which
		// variables are surfaced to external systems (e.g. disguise/RenderStream reads
		// "Instance Editable" public properties). Mirrors the bit logic in HandleSetVariableMetadata.
		// "Instance Editable" in the BP editor == CPF_Edit set AND CPF_DisableEditOnInstance clear.
		const uint64 PropFlags = V.PropertyFlags;
		VJ->SetBoolField(TEXT("instanceEditable"),
			(PropFlags & CPF_Edit) != 0 && (PropFlags & CPF_DisableEditOnInstance) == 0);
		VJ->SetBoolField(TEXT("exposeOnSpawn"), (PropFlags & CPF_ExposeOnSpawn) != 0);
		VJ->SetBoolField(TEXT("blueprintReadOnly"), (PropFlags & CPF_BlueprintReadOnly) != 0);
		Vars.Add(MakeShared<FJsonValueObject>(VJ));
	}
	J->SetArrayField(TEXT("variables"), Vars);

	// Interfaces
	TArray<TSharedPtr<FJsonValue>> Ifaces;
	for (const FBPInterfaceDescription& I : BP->ImplementedInterfaces)
	{
		if (I.Interface)
			Ifaces.Add(MakeShared<FJsonValueString>(I.Interface->GetName()));
	}
	J->SetArrayField(TEXT("interfaces"), Ifaces);

	// Graphs
	TArray<TSharedPtr<FJsonValue>> GraphArr;
	TArray<UEdGraph*> AllGraphs;
	BP->GetAllGraphs(AllGraphs);
	for (UEdGraph* Graph : AllGraphs)
	{
		if (!Graph) continue;
		TSharedPtr<FJsonObject> GJ = SerializeGraph(Graph);
		if (GJ.IsValid())
			GraphArr.Add(MakeShared<FJsonValueObject>(GJ.ToSharedRef()));
	}
	J->SetArrayField(TEXT("graphs"), GraphArr);
	return J;
}

TSharedPtr<FJsonObject> FBlueprintMCPServer::SerializeGraph(UEdGraph* Graph)
{
	TSharedRef<FJsonObject> GJ = MakeShared<FJsonObject>();
	GJ->SetStringField(TEXT("name"), Graph->GetName());
	GJ->SetStringField(TEXT("schema"), Graph->Schema ? Graph->Schema->GetClass()->GetName() : TEXT("Unknown"));

	// Detect animation graph subtypes
	if (Cast<UAnimationStateMachineGraph>(Graph))
	{
		GJ->SetStringField(TEXT("graphType"), TEXT("StateMachine"));
		// Find entry state by following entry node's output pin
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (UAnimStateEntryNode* EntryNode = Cast<UAnimStateEntryNode>(Node))
			{
				for (UEdGraphPin* Pin : EntryNode->Pins)
				{
					if (Pin->Direction == EGPD_Output && Pin->LinkedTo.Num() > 0)
					{
						UEdGraphNode* LinkedNode = Pin->LinkedTo[0]->GetOwningNode();
						if (UAnimStateNode* StateNode = Cast<UAnimStateNode>(LinkedNode))
						{
							GJ->SetStringField(TEXT("entryState"), StateNode->GetStateName());
						}
					}
				}
				break;
			}
		}
	}
	else if (Cast<UAnimationGraph>(Graph))
	{
		GJ->SetStringField(TEXT("graphType"), TEXT("AnimGraph"));
	}
	else if (Cast<UAnimationTransitionGraph>(Graph))
	{
		GJ->SetStringField(TEXT("graphType"), TEXT("TransitionRule"));
	}

	TArray<TSharedPtr<FJsonValue>> Nodes;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (!Node) continue;
		TSharedPtr<FJsonObject> NJ = SerializeNode(Node);
		if (NJ.IsValid())
			Nodes.Add(MakeShared<FJsonValueObject>(NJ.ToSharedRef()));
	}
	GJ->SetArrayField(TEXT("nodes"), Nodes);
	return GJ;
}

TSharedPtr<FJsonObject> FBlueprintMCPServer::SerializeNode(UEdGraphNode* Node)
{
	TSharedRef<FJsonObject> NJ = MakeShared<FJsonObject>();
	NJ->SetStringField(TEXT("id"), Node->NodeGuid.ToString());
	NJ->SetStringField(TEXT("class"), Node->GetClass()->GetName());
	NJ->SetStringField(TEXT("title"), Node->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
	if (!Node->NodeComment.IsEmpty())
		NJ->SetStringField(TEXT("comment"), Node->NodeComment);
	NJ->SetNumberField(TEXT("posX"), Node->NodePosX);
	NJ->SetNumberField(TEXT("posY"), Node->NodePosY);

	// Material graph node — extract UMaterialExpression data
	if (UMaterialGraphNode* MatNode = Cast<UMaterialGraphNode>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("MaterialExpression"));
		if (MatNode->MaterialExpression)
		{
			TSharedPtr<FJsonObject> ExprJson = SerializeMaterialExpression(MatNode->MaterialExpression);
			if (ExprJson.IsValid())
			{
				NJ->SetObjectField(TEXT("expression"), ExprJson);
			}
		}
	}
	// Animation Blueprint node types
	else if (auto* SMNode = Cast<UAnimGraphNode_StateMachine>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimStateMachine"));
		if (SMNode->EditorStateMachineGraph)
		{
			NJ->SetStringField(TEXT("stateMachineName"), SMNode->EditorStateMachineGraph->GetName());
			int32 StateCount = 0, TransitionCount = 0;
			for (UEdGraphNode* SubNode : SMNode->EditorStateMachineGraph->Nodes)
			{
				if (Cast<UAnimStateNode>(SubNode)) StateCount++;
				else if (Cast<UAnimStateTransitionNode>(SubNode)) TransitionCount++;
			}
			NJ->SetNumberField(TEXT("stateCount"), StateCount);
			NJ->SetNumberField(TEXT("transitionCount"), TransitionCount);
		}
	}
	else if (auto* SeqPlayer = Cast<UAnimGraphNode_SequencePlayer>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimSequencePlayer"));
		if (UAnimationAsset* Asset = SeqPlayer->GetAnimationAsset())
		{
			NJ->SetStringField(TEXT("animationAsset"), Asset->GetName());
			NJ->SetStringField(TEXT("animationAssetPath"), Asset->GetPathName());
		}
	}
	else if (auto* BSPlayer = Cast<UAnimGraphNode_BlendSpacePlayer>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimBlendSpacePlayer"));
		if (UAnimationAsset* Asset = BSPlayer->GetAnimationAsset())
		{
			NJ->SetStringField(TEXT("blendSpaceAsset"), Asset->GetName());
			NJ->SetStringField(TEXT("blendSpaceAssetPath"), Asset->GetPathName());
		}
	}
	else if (auto* AssetPlayer = Cast<UAnimGraphNode_AssetPlayerBase>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimAssetPlayer"));
		if (UAnimationAsset* Asset = AssetPlayer->GetAnimationAsset())
		{
			NJ->SetStringField(TEXT("animationAsset"), Asset->GetName());
			NJ->SetStringField(TEXT("animationAssetPath"), Asset->GetPathName());
		}
	}
	else if (Cast<UAnimGraphNode_Base>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimNode"));
	}
	else if (auto* StateNode = Cast<UAnimStateNode>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimState"));
		NJ->SetStringField(TEXT("stateName"), StateNode->GetStateName());
		NJ->SetBoolField(TEXT("bAlwaysResetOnEntry"), StateNode->bAlwaysResetOnEntry);
	}
	else if (auto* TransNode = Cast<UAnimStateTransitionNode>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimTransition"));
		if (UAnimStateNode* FromState = Cast<UAnimStateNode>(TransNode->GetPreviousState()))
		{
			NJ->SetStringField(TEXT("fromState"), FromState->GetStateName());
		}
		if (UAnimStateNode* ToState = Cast<UAnimStateNode>(TransNode->GetNextState()))
		{
			NJ->SetStringField(TEXT("toState"), ToState->GetStateName());
		}
		NJ->SetNumberField(TEXT("crossfadeDuration"), TransNode->CrossfadeDuration);
		NJ->SetNumberField(TEXT("blendMode"), (int32)TransNode->BlendMode);
		NJ->SetNumberField(TEXT("priorityOrder"), TransNode->PriorityOrder);
		NJ->SetNumberField(TEXT("logicType"), (int32)TransNode->LogicType.GetValue());
		NJ->SetBoolField(TEXT("bBidirectional"), TransNode->Bidirectional);
	}
	else if (Cast<UAnimStateConduitNode>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimConduit"));
	}
	else if (Cast<UAnimStateEntryNode>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("AnimStateEntry"));
	}
	// K2Node specifics — check CallParentFunction before CallFunction (inheritance)
	else if (auto* CPF = Cast<UK2Node_CallParentFunction>(Node))
	{
		NJ->SetStringField(TEXT("functionName"), CPF->FunctionReference.GetMemberName().ToString());
		if (CPF->FunctionReference.GetMemberParentClass())
			NJ->SetStringField(TEXT("targetClass"), CPF->FunctionReference.GetMemberParentClass()->GetName());
		NJ->SetStringField(TEXT("nodeType"), TEXT("CallParentFunction"));
	}
	else if (auto* CF = Cast<UK2Node_CallFunction>(Node))
	{
		NJ->SetStringField(TEXT("functionName"), CF->FunctionReference.GetMemberName().ToString());
		if (CF->FunctionReference.GetMemberParentClass())
			NJ->SetStringField(TEXT("targetClass"), CF->FunctionReference.GetMemberParentClass()->GetName());
	}
	else if (auto* FE = Cast<UK2Node_FunctionEntry>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("FunctionEntry"));

		// Serialize UserDefinedPins (parameter names and types)
		TArray<TSharedPtr<FJsonValue>> ParamArr;
		for (const TSharedPtr<FUserPinInfo>& PinInfo : FE->UserDefinedPins)
		{
			if (!PinInfo.IsValid()) continue;
			TSharedRef<FJsonObject> ParamJ = MakeShared<FJsonObject>();
			ParamJ->SetStringField(TEXT("name"), PinInfo->PinName.ToString());
			FString ParamType = PinInfo->PinType.PinCategory.ToString();
			ParamJ->SetStringField(TEXT("type"), ParamType);
			if (PinInfo->PinType.PinSubCategoryObject.IsValid())
				ParamJ->SetStringField(TEXT("subtype"), PinInfo->PinType.PinSubCategoryObject->GetName());
			else if (ParamType == TEXT("None") || ParamType.IsEmpty())
				ParamJ->SetBoolField(TEXT("typeUnknown"), true);
			ParamArr.Add(MakeShared<FJsonValueObject>(ParamJ));
		}
		NJ->SetArrayField(TEXT("parameters"), ParamArr);
	}
	// CLAUDE-NOTE: CustomEvent must be checked BEFORE the generic Event branch — UK2Node_CustomEvent
	// derives from UK2Node_Event, so the old order made this branch dead code: custom events were
	// reported as nodeType "Event" and their parameter list never serialized. Same inheritance trap
	// as the CallParentFunction/CallFunction pair above.
	else if (auto* CE = Cast<UK2Node_CustomEvent>(Node))
	{
		NJ->SetStringField(TEXT("eventName"), CE->CustomFunctionName.ToString());
		NJ->SetStringField(TEXT("nodeType"), TEXT("CustomEvent"));
		// Details-panel button flag (docs/KNOWN-ISSUE-call-in-editor.md)
		NJ->SetBoolField(TEXT("callInEditor"), CE->bCallInEditor);

		// Serialize UserDefinedPins (parameter names and types)
		TArray<TSharedPtr<FJsonValue>> ParamArr;
		for (const TSharedPtr<FUserPinInfo>& PinInfo : CE->UserDefinedPins)
		{
			if (!PinInfo.IsValid()) continue;
			TSharedRef<FJsonObject> ParamJ = MakeShared<FJsonObject>();
			ParamJ->SetStringField(TEXT("name"), PinInfo->PinName.ToString());
			FString ParamType = PinInfo->PinType.PinCategory.ToString();
			ParamJ->SetStringField(TEXT("type"), ParamType);
			if (PinInfo->PinType.PinSubCategoryObject.IsValid())
				ParamJ->SetStringField(TEXT("subtype"), PinInfo->PinType.PinSubCategoryObject->GetName());
			else if (ParamType == TEXT("None") || ParamType.IsEmpty())
				ParamJ->SetBoolField(TEXT("typeUnknown"), true);
			ParamArr.Add(MakeShared<FJsonValueObject>(ParamJ));
		}
		NJ->SetArrayField(TEXT("parameters"), ParamArr);
	}
	else if (auto* Ev = Cast<UK2Node_Event>(Node))
	{
		NJ->SetStringField(TEXT("eventName"), Ev->EventReference.GetMemberName().ToString());
		NJ->SetStringField(TEXT("nodeType"), Ev->bOverrideFunction ? TEXT("OverrideEvent") : TEXT("Event"));
	}
	else if (auto* VG = Cast<UK2Node_VariableGet>(Node))
	{
		NJ->SetStringField(TEXT("variableName"), VG->GetVarName().ToString());
		NJ->SetStringField(TEXT("nodeType"), TEXT("VariableGet"));
	}
	else if (auto* VS = Cast<UK2Node_VariableSet>(Node))
	{
		NJ->SetStringField(TEXT("variableName"), VS->GetVarName().ToString());
		NJ->SetStringField(TEXT("nodeType"), TEXT("VariableSet"));
	}
	else if (auto* MI = Cast<UK2Node_MacroInstance>(Node))
	{
		if (MI->GetMacroGraph())
			NJ->SetStringField(TEXT("macroName"), MI->GetMacroGraph()->GetName());
		NJ->SetStringField(TEXT("nodeType"), TEXT("MacroInstance"));
	}
	else if (auto* DC = Cast<UK2Node_DynamicCast>(Node))
	{
		if (DC->TargetType)
			NJ->SetStringField(TEXT("castTarget"), DC->TargetType->GetName());
		NJ->SetStringField(TEXT("nodeType"), TEXT("DynamicCast"));
	}
	else if (Cast<UK2Node_IfThenElse>(Node))
	{
		NJ->SetStringField(TEXT("nodeType"), TEXT("Branch"));
	}

	// Pins
	TArray<TSharedPtr<FJsonValue>> Pins;
	for (UEdGraphPin* Pin : Node->Pins)
	{
		if (!Pin || Pin->bHidden) continue;
		TSharedPtr<FJsonObject> PJ = SerializePin(Pin);
		if (PJ.IsValid())
			Pins.Add(MakeShared<FJsonValueObject>(PJ.ToSharedRef()));
	}
	NJ->SetArrayField(TEXT("pins"), Pins);
	return NJ;
}

TSharedPtr<FJsonObject> FBlueprintMCPServer::SerializePin(UEdGraphPin* Pin)
{
	TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
	PJ->SetStringField(TEXT("name"), Pin->PinName.ToString());
	PJ->SetStringField(TEXT("direction"), Pin->Direction == EGPD_Input ? TEXT("Input") : TEXT("Output"));
	PJ->SetStringField(TEXT("type"), Pin->PinType.PinCategory.ToString());
	if (Pin->PinType.PinSubCategoryObject.IsValid())
		PJ->SetStringField(TEXT("subtype"), Pin->PinType.PinSubCategoryObject->GetName());
	if (!Pin->DefaultValue.IsEmpty())
		PJ->SetStringField(TEXT("defaultValue"), Pin->DefaultValue);

	if (Pin->LinkedTo.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> Conns;
		for (UEdGraphPin* Linked : Pin->LinkedTo)
		{
			if (!Linked || !Linked->GetOwningNode()) continue;
			TSharedRef<FJsonObject> CJ = MakeShared<FJsonObject>();
			CJ->SetStringField(TEXT("nodeId"), Linked->GetOwningNode()->NodeGuid.ToString());
			CJ->SetStringField(TEXT("pinName"), Linked->PinName.ToString());
			Conns.Add(MakeShared<FJsonValueObject>(CJ));
		}
		PJ->SetArrayField(TEXT("connections"), Conns);
	}
	return PJ;
}

// ============================================================
// FindClassByName — locate a UClass by name (C++ or Blueprint)
// ============================================================

UClass* FBlueprintMCPServer::FindClassByName(const FString& ClassName)
{
	// Exact match first (handles both C++ classes and Blueprint _C classes)
	for (TObjectIterator<UClass> It; It; ++It)
	{
		FString Name = It->GetName();
		if (Name == ClassName || Name == ClassName + TEXT("_C"))
		{
			return *It;
		}
	}

	// Case-insensitive fallback
	for (TObjectIterator<UClass> It; It; ++It)
	{
		FString Name = It->GetName();
		if (Name.Equals(ClassName, ESearchCase::IgnoreCase) ||
			Name.Equals(ClassName + TEXT("_C"), ESearchCase::IgnoreCase))
		{
			return *It;
		}
	}

	return nullptr;
}

// ============================================================
// ResolveTypeFromString — shared type resolution helper
// ============================================================

bool FBlueprintMCPServer::ResolveTypeFromString(
	const FString& TypeName, FEdGraphPinType& OutPinType, FString& OutError)
{
	FString TypeLower = TypeName.ToLower();

	if (TypeLower == TEXT("bool") || TypeLower == TEXT("boolean"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
	}
	else if (TypeLower == TEXT("int") || TypeLower == TEXT("int32") || TypeLower == TEXT("integer"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Int;
	}
	else if (TypeLower == TEXT("int64"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Int64;
	}
	else if (TypeLower == TEXT("float") || TypeLower == TEXT("double") || TypeLower == TEXT("real"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Real;
		OutPinType.PinSubCategory = TEXT("double");
	}
	else if (TypeLower == TEXT("string"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_String;
	}
	else if (TypeLower == TEXT("name"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Name;
	}
	else if (TypeLower == TEXT("text"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Text;
	}
	else if (TypeLower == TEXT("byte"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
	}
	else if (TypeLower == TEXT("vector") || TypeLower == TEXT("fvector"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		OutPinType.PinSubCategoryObject = TBaseStructure<FVector>::Get();
	}
	else if (TypeLower == TEXT("rotator") || TypeLower == TEXT("frotator"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		OutPinType.PinSubCategoryObject = TBaseStructure<FRotator>::Get();
	}
	else if (TypeLower == TEXT("transform") || TypeLower == TEXT("ftransform"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		OutPinType.PinSubCategoryObject = TBaseStructure<FTransform>::Get();
	}
	else if (TypeLower == TEXT("linearcolor") || TypeLower == TEXT("flinearcolor"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		OutPinType.PinSubCategoryObject = TBaseStructure<FLinearColor>::Get();
	}
	else if (TypeLower == TEXT("vector2d") || TypeLower == TEXT("fvector2d"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		OutPinType.PinSubCategoryObject = TBaseStructure<FVector2D>::Get();
	}
	else if (TypeLower == TEXT("object"))
	{
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		OutPinType.PinSubCategoryObject = UObject::StaticClass();
	}
	else if (TypeName.StartsWith(TEXT("object:"), ESearchCase::IgnoreCase))
	{
		FString ClassName = TypeName.Mid(7); // after "object:"
		UClass* FoundClass = FindClassByName(ClassName);
		if (!FoundClass)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found for object reference type"), *ClassName);
			return false;
		}
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		OutPinType.PinSubCategoryObject = FoundClass;
	}
	else if (TypeName.StartsWith(TEXT("softobject:"), ESearchCase::IgnoreCase))
	{
		FString ClassName = TypeName.Mid(11); // after "softobject:"
		UClass* FoundClass = FindClassByName(ClassName);
		if (!FoundClass)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found for soft object reference type"), *ClassName);
			return false;
		}
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_SoftObject;
		OutPinType.PinSubCategoryObject = FoundClass;
	}
	else if (TypeName.StartsWith(TEXT("class:"), ESearchCase::IgnoreCase))
	{
		FString ClassName = TypeName.Mid(6); // after "class:"
		UClass* FoundClass = FindClassByName(ClassName);
		if (!FoundClass)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found for class reference type (TSubclassOf)"), *ClassName);
			return false;
		}
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Class;
		OutPinType.PinSubCategoryObject = FoundClass;
	}
	else if (TypeName.StartsWith(TEXT("softclass:"), ESearchCase::IgnoreCase))
	{
		FString ClassName = TypeName.Mid(10); // after "softclass:"
		UClass* FoundClass = FindClassByName(ClassName);
		if (!FoundClass)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found for soft class reference type"), *ClassName);
			return false;
		}
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_SoftClass;
		OutPinType.PinSubCategoryObject = FoundClass;
	}
	else if (TypeName.StartsWith(TEXT("interface:"), ESearchCase::IgnoreCase))
	{
		FString ClassName = TypeName.Mid(10); // after "interface:"
		UClass* FoundClass = FindClassByName(ClassName);
		if (!FoundClass)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found for interface reference type"), *ClassName);
			return false;
		}
		OutPinType.PinCategory = UEdGraphSchema_K2::PC_Interface;
		OutPinType.PinSubCategoryObject = FoundClass;
	}
	else
	{
		// Try as a struct (F-prefix or raw name)
		FString InternalName = TypeName;
		bool bTriedAsStruct = false;

		if (TypeName.StartsWith(TEXT("F")) || TypeName.StartsWith(TEXT("S_")) || (!TypeName.StartsWith(TEXT("E"))))
		{
			if (TypeName.StartsWith(TEXT("F")))
			{
				InternalName = TypeName.Mid(1);
			}

			UScriptStruct* FoundStruct = FindFirstObject<UScriptStruct>(*InternalName);
			if (!FoundStruct)
			{
				for (TObjectIterator<UScriptStruct> It; It; ++It)
				{
					if (It->GetName() == InternalName || It->GetName() == TypeName)
					{
						FoundStruct = *It;
						break;
					}
				}
			}

			if (FoundStruct)
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
				OutPinType.PinSubCategoryObject = FoundStruct;
				bTriedAsStruct = true;
			}
		}

		if (!bTriedAsStruct)
		{
			// Try as an enum (E-prefix or raw name)
			FString EnumInternalName = TypeName;
			if (TypeName.StartsWith(TEXT("E")))
			{
				EnumInternalName = TypeName.Mid(1);
			}

			UEnum* FoundEnum = FindFirstObject<UEnum>(*EnumInternalName);
			if (!FoundEnum)
			{
				for (TObjectIterator<UEnum> It; It; ++It)
				{
					if (It->GetName() == EnumInternalName || It->GetName() == TypeName)
					{
						FoundEnum = *It;
						break;
					}
				}
			}

			if (FoundEnum)
			{
				if (FoundEnum->GetCppForm() == UEnum::ECppForm::EnumClass)
				{
					OutPinType.PinCategory = UEdGraphSchema_K2::PC_Enum;
				}
				else
				{
					OutPinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
				}
				OutPinType.PinSubCategoryObject = FoundEnum;
			}
			else
			{
				OutError = FString::Printf(
					TEXT("Unknown type '%s'. Use: bool, int, float, string, name, text, byte, vector, rotator, transform, object, a struct/enum name (e.g. FVector, EMyEnum), or colon syntax for references (object:Actor, softobject:Actor, class:Actor, softclass:Actor, interface:MyInterface)"),
					*TypeName);
				return false;
			}
		}
	}

	return true;
}

// ============================================================
// Material helpers
// ============================================================

FAssetData* FBlueprintMCPServer::FindMaterialAsset(const FString& NameOrPath)
{
	for (FAssetData& Asset : AllMaterialAssets)
	{
		if (Asset.AssetName.ToString() == NameOrPath || Asset.PackageName.ToString() == NameOrPath)
			return &Asset;
	}
	for (FAssetData& Asset : AllMaterialAssets)
	{
		if (Asset.AssetName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase) ||
			Asset.PackageName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase))
			return &Asset;
	}
	return nullptr;
}

void FBlueprintMCPServer::EnsureMaterialGraph(UMaterial* Material)
{
	if (!Material) return;
	if (!Material->MaterialGraph)
	{
		// In commandlet/headless mode the MaterialGraph is not auto-created.
		// Replicate what the Material Editor does on open (MaterialEditor.cpp:619).
		Material->MaterialGraph = CastChecked<UMaterialGraph>(
			FBlueprintEditorUtils::CreateNewGraph(
				Material, NAME_None,
				UMaterialGraph::StaticClass(),
				UMaterialGraphSchema::StaticClass()));
		Material->MaterialGraph->Material = Material;
		Material->MaterialGraph->RebuildGraph();
	}
}

UMaterial* FBlueprintMCPServer::LoadMaterialByName(const FString& NameOrPath, FString& OutError)
{
	FAssetData* Asset = FindMaterialAsset(NameOrPath);
	if (Asset)
	{
		UMaterial* Mat = Cast<UMaterial>(Asset->GetAsset());
		if (Mat) return Mat;
	}
	OutError = FString::Printf(TEXT("Material '%s' not found. Use list_materials to see available assets."), *NameOrPath);
	return nullptr;
}

FAssetData* FBlueprintMCPServer::FindMaterialInstanceAsset(const FString& NameOrPath)
{
	for (FAssetData& Asset : AllMaterialInstanceAssets)
	{
		if (Asset.AssetName.ToString() == NameOrPath || Asset.PackageName.ToString() == NameOrPath)
			return &Asset;
	}
	for (FAssetData& Asset : AllMaterialInstanceAssets)
	{
		if (Asset.AssetName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase) ||
			Asset.PackageName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase))
			return &Asset;
	}
	return nullptr;
}

UMaterialInstanceConstant* FBlueprintMCPServer::LoadMaterialInstanceByName(const FString& NameOrPath, FString& OutError)
{
	FAssetData* Asset = FindMaterialInstanceAsset(NameOrPath);
	if (Asset)
	{
		UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(Asset->GetAsset());
		if (MI) return MI;
	}
	OutError = FString::Printf(TEXT("Material Instance '%s' not found. Use list_materials to see available assets."), *NameOrPath);
	return nullptr;
}

FAssetData* FBlueprintMCPServer::FindMaterialFunctionAsset(const FString& NameOrPath)
{
	for (FAssetData& Asset : AllMaterialFunctionAssets)
	{
		if (Asset.AssetName.ToString() == NameOrPath || Asset.PackageName.ToString() == NameOrPath)
			return &Asset;
	}
	for (FAssetData& Asset : AllMaterialFunctionAssets)
	{
		if (Asset.AssetName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase) ||
			Asset.PackageName.ToString().Equals(NameOrPath, ESearchCase::IgnoreCase))
			return &Asset;
	}
	return nullptr;
}

UMaterialFunction* FBlueprintMCPServer::LoadMaterialFunctionByName(const FString& NameOrPath, FString& OutError)
{
	FAssetData* Asset = FindMaterialFunctionAsset(NameOrPath);
	if (Asset)
	{
		UMaterialFunction* MF = Cast<UMaterialFunction>(Asset->GetAsset());
		if (MF) return MF;
	}
	OutError = FString::Printf(TEXT("Material Function '%s' not found. Use list_material_functions to see available assets."), *NameOrPath);
	return nullptr;
}

bool FBlueprintMCPServer::SaveMaterialPackage(UMaterial* Material)
{
	if (!Material) return false;
	return SaveGenericPackage(Material);
}

bool FBlueprintMCPServer::SaveGenericPackage(UObject* Asset)
{
	if (!Asset) return false;
	UPackage* Package = Asset->GetPackage();
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: SaveGenericPackage — begin for '%s'"), *Asset->GetName());

	FString PackageFilename = FPackageName::LongPackageNameToFilename(
		Package->GetName(), FPackageName::GetAssetPackageExtension());
	PackageFilename = FPaths::ConvertRelativePathToFull(PackageFilename);

	// See the matching block in SaveBlueprintPackage for why this checks out via source control
	// first (github.com/mirno-ehf/ue5-mcp#88, #66) — this is the shared save path used by
	// materials, Niagara, Groom, Mirror Data Tables, and the new DataTable/CurveTable/DataAsset
	// creation tools, so it's the highest-value of the two call sites to fix.
	if (USourceControlHelpers::IsEnabled())
	{
		USourceControlHelpers::CheckOutFile(PackageFilename, /*bSilent=*/true);
	}
	if (FPlatformFileManager::Get().GetPlatformFile().IsReadOnly(*PackageFilename))
	{
		FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*PackageFilename, false);
	}

	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	SaveArgs.SaveFlags = SAVE_NoError;

	ESavePackageResult SaveResult = ESavePackageResult::Error;
#if PLATFORM_WINDOWS
	int32 SEHCode = TrySavePackageSEH(Package, Asset, *PackageFilename, &SaveArgs, &SaveResult);
	if (SEHCode != 0)
	{
		UE_LOG(LogTemp, Error, TEXT("BlueprintMCP: SaveGenericPackage CRASHED (SEH exception)"));
	}
#else
	FSavePackageResultStruct Result = UPackage::Save(Package, Asset, *PackageFilename, SaveArgs);
	SaveResult = Result.Result;
#endif

	bool bSuccess = (SaveResult == ESavePackageResult::Success);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: SaveGenericPackage — %s for '%s'"),
		bSuccess ? TEXT("SUCCEEDED") : TEXT("FAILED"), *Asset->GetName());
	return bSuccess;
}

TSharedPtr<FJsonObject> FBlueprintMCPServer::SerializeMaterialExpression(UMaterialExpression* Expression)
{
	if (!Expression) return nullptr;

	TSharedRef<FJsonObject> EJ = MakeShared<FJsonObject>();
	EJ->SetStringField(TEXT("class"), Expression->GetClass()->GetName());
	EJ->SetStringField(TEXT("name"), Expression->GetName());
	EJ->SetStringField(TEXT("description"), Expression->GetDescription());
	EJ->SetNumberField(TEXT("posX"), Expression->MaterialExpressionEditorX);
	EJ->SetNumberField(TEXT("posY"), Expression->MaterialExpressionEditorY);

	if (auto* SP = Cast<UMaterialExpressionScalarParameter>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("ScalarParameter"));
		EJ->SetStringField(TEXT("parameterName"), SP->ParameterName.ToString());
		EJ->SetNumberField(TEXT("defaultValue"), SP->DefaultValue);
		EJ->SetStringField(TEXT("group"), SP->Group.ToString());
	}
	else if (auto* VP = Cast<UMaterialExpressionVectorParameter>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("VectorParameter"));
		EJ->SetStringField(TEXT("parameterName"), VP->ParameterName.ToString());
		TSharedRef<FJsonObject> DefVal = MakeShared<FJsonObject>();
		DefVal->SetNumberField(TEXT("r"), VP->DefaultValue.R);
		DefVal->SetNumberField(TEXT("g"), VP->DefaultValue.G);
		DefVal->SetNumberField(TEXT("b"), VP->DefaultValue.B);
		DefVal->SetNumberField(TEXT("a"), VP->DefaultValue.A);
		EJ->SetObjectField(TEXT("defaultValue"), DefVal);
		EJ->SetStringField(TEXT("group"), VP->Group.ToString());
	}
	else if (auto* TP = Cast<UMaterialExpressionTextureSampleParameter2D>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("TextureSampleParameter2D"));
		EJ->SetStringField(TEXT("parameterName"), TP->ParameterName.ToString());
		if (TP->Texture)
			EJ->SetStringField(TEXT("texture"), TP->Texture->GetPathName());
		EJ->SetStringField(TEXT("group"), TP->Group.ToString());
	}
	else if (auto* SSP = Cast<UMaterialExpressionStaticSwitchParameter>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("StaticSwitchParameter"));
		EJ->SetStringField(TEXT("parameterName"), SSP->ParameterName.ToString());
		EJ->SetBoolField(TEXT("defaultValue"), SSP->DefaultValue);
		EJ->SetStringField(TEXT("group"), SSP->Group.ToString());
	}
	else if (auto* SC = Cast<UMaterialExpressionConstant>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("Constant"));
		EJ->SetNumberField(TEXT("value"), SC->R);
	}
	else if (auto* C3 = Cast<UMaterialExpressionConstant3Vector>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("Constant3Vector"));
		TSharedRef<FJsonObject> Val = MakeShared<FJsonObject>();
		Val->SetNumberField(TEXT("r"), C3->Constant.R);
		Val->SetNumberField(TEXT("g"), C3->Constant.G);
		Val->SetNumberField(TEXT("b"), C3->Constant.B);
		EJ->SetObjectField(TEXT("value"), Val);
	}
	else if (auto* C4 = Cast<UMaterialExpressionConstant4Vector>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("Constant4Vector"));
		TSharedRef<FJsonObject> Val = MakeShared<FJsonObject>();
		Val->SetNumberField(TEXT("r"), C4->Constant.R);
		Val->SetNumberField(TEXT("g"), C4->Constant.G);
		Val->SetNumberField(TEXT("b"), C4->Constant.B);
		Val->SetNumberField(TEXT("a"), C4->Constant.A);
		EJ->SetObjectField(TEXT("value"), Val);
	}
	else if (auto* TS = Cast<UMaterialExpressionTextureSample>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("TextureSample"));
		if (TS->Texture)
			EJ->SetStringField(TEXT("texture"), TS->Texture->GetPathName());
	}
	else if (auto* TC = Cast<UMaterialExpressionTextureCoordinate>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("TextureCoordinate"));
		EJ->SetNumberField(TEXT("coordinateIndex"), TC->CoordinateIndex);
		EJ->SetNumberField(TEXT("uTiling"), TC->UTiling);
		EJ->SetNumberField(TEXT("vTiling"), TC->VTiling);
	}
	else if (auto* CM = Cast<UMaterialExpressionComponentMask>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("ComponentMask"));
		EJ->SetBoolField(TEXT("r"), CM->R != 0);
		EJ->SetBoolField(TEXT("g"), CM->G != 0);
		EJ->SetBoolField(TEXT("b"), CM->B != 0);
		EJ->SetBoolField(TEXT("a"), CM->A != 0);
	}
	else if (auto* Custom = Cast<UMaterialExpressionCustom>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("Custom"));
		EJ->SetStringField(TEXT("code"), Custom->Code);
		EJ->SetStringField(TEXT("outputType"), StaticEnum<ECustomMaterialOutputType>()->GetNameStringByValue((int64)Custom->OutputType));
	}
	else if (auto* FI = Cast<UMaterialExpressionFunctionInput>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("FunctionInput"));
		EJ->SetStringField(TEXT("inputName"), FI->InputName.ToString());
	}
	else if (auto* FO = Cast<UMaterialExpressionFunctionOutput>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("FunctionOutput"));
		EJ->SetStringField(TEXT("outputName"), FO->OutputName.ToString());
	}
	else if (auto* MFC = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
	{
		EJ->SetStringField(TEXT("expressionType"), TEXT("MaterialFunctionCall"));
		if (MFC->MaterialFunction)
			EJ->SetStringField(TEXT("functionName"), MFC->MaterialFunction->GetName());
	}
	else
	{
		EJ->SetStringField(TEXT("expressionType"), Expression->GetClass()->GetName());
	}

	return EJ;
}

// ============================================================
// HandleExecCommand — execute an editor console command
// ============================================================

/**
 * Custom output device that captures console command output into a string.
 */
class FStringOutputDeviceCapture : public FOutputDevice
{
public:
	FString CapturedOutput;

	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		if (!CapturedOutput.IsEmpty())
		{
			CapturedOutput += TEXT("\n");
		}
		CapturedOutput += V;
	}
};

FString FBlueprintMCPServer::HandleExecCommand(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."));
	}

	FString Command;
	if (!Json->TryGetStringField(TEXT("command"), Command) || Command.IsEmpty())
	{
		return MakeErrorJson(TEXT("Missing required field: 'command'."));
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: exec_command(\"%s\")"), *Command);

	// Editor-only: refuse if running in commandlet mode (no GEditor/GWorld for most commands)
	if (!bIsEditor)
	{
		return MakeErrorJson(TEXT("exec_command is only available in editor mode. Open the UE5 editor to use this tool."));
	}

	// Capture output from the command
	FStringOutputDeviceCapture OutputCapture;

	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	bool bSuccess = GEngine->Exec(World, *Command, OutputCapture);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), bSuccess);
	Result->SetStringField(TEXT("command"), Command);
	Result->SetStringField(TEXT("output"), OutputCapture.CapturedOutput);

	return JsonToString(Result);
}
