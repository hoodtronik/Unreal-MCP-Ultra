#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "AssetRegistry/AssetData.h"
#include "HttpResultCallback.h"
#include "EdGraph/EdGraphPin.h"

class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;
class FLevelEditorViewportClient;
class FViewport;
class UBlueprint;
class UWidgetBlueprint;
class UMaterial;
class UMaterialInstanceConstant;
class UMaterialFunction;
class UMaterialExpression;
class UWorld;
class ULevel;
class AActor;

// CLAUDE-NOTE: small, stable set of machine-checkable error codes for the TS layer to branch on —
// the scoped-down "TResult<T> + centralized error codes" item (see FBlueprintMCPServer::MakeErrorJson's
// overload for the scoping rationale: new handlers only, ~150 existing ones untouched). Plain
// `inline const TCHAR*` (not a UENUM) so they serialize directly with no ToString() ceremony and
// a new code doesn't require touching a central enum declaration.
namespace MCPErrorCodes
{
	inline const TCHAR* NotFound = TEXT("not_found");
	inline const TCHAR* AlreadyExists = TEXT("already_exists");
	inline const TCHAR* InvalidInput = TEXT("invalid_input");
	inline const TCHAR* OperationFailed = TEXT("operation_failed");
}

// ----- Snapshot data structures -----

struct FPinConnectionRecord
{
	FString SourceNodeGuid;
	FString SourcePinName;
	FString TargetNodeGuid;
	FString TargetPinName;
};

struct FNodeRecord
{
	FString NodeGuid;
	FString NodeClass;
	FString NodeTitle;
	FString StructType; // for Break/Make nodes
};

struct FGraphSnapshotData
{
	TArray<FNodeRecord> Nodes;
	TArray<FPinConnectionRecord> Connections;
};

struct FGraphSnapshot
{
	FString SnapshotId;
	FString BlueprintName;
	FString BlueprintPath;
	FDateTime CreatedAt;
	TMap<FString, FGraphSnapshotData> Graphs; // graphName -> data
};

/**
 * FBlueprintMCPServer — plain C++ class (not a UCLASS) that owns all HTTP
 * serving logic for the Blueprint MCP protocol.
 *
 * Both the standalone commandlet (UBlueprintMCPCommandlet) and the in-editor
 * subsystem (UBlueprintMCPEditorSubsystem) delegate to an instance of this
 * class. The only difference is *who ticks the engine*:
 *   - Commandlet: manual FTSTicker loop
 *   - Editor subsystem: UE editor tick via FTickableEditorObject
 */
class FBlueprintMCPServer
{
public:
	/** Scan asset registry, bind HTTP routes, start listener on the given port.
	 *  Set bEditorMode=true when hosted inside the UE5 editor (disables /api/shutdown). */
	bool Start(int32 InPort, bool bEditorMode = false);

	/** Stop the HTTP listener and clean up. */
	void Stop();

	/**
	 * Dequeue and handle ONE pending HTTP request on the calling (game) thread.
	 * Call this every tick from whichever host owns this server.
	 * Returns true if a request was processed.
	 */
	bool ProcessOneRequest();

	/** Whether the HTTP server is currently listening. */
	bool IsRunning() const { return bRunning; }

	/** Port the server is listening on. */
	int32 GetPort() const { return Port; }

	/** Number of indexed Blueprint assets. */
	int32 GetBlueprintCount() const { return AllBlueprintAssets.Num(); }

	/** Number of indexed Map assets. */
	int32 GetMapCount() const { return AllMapAssets.Num(); }

	/** Number of indexed Material assets. */
	int32 GetMaterialCount() const { return AllMaterialAssets.Num(); }

	/** Number of indexed Material Instance assets. */
	int32 GetMaterialInstanceCount() const { return AllMaterialInstanceAssets.Num(); }

	/** Re-scan the Asset Registry. Public so the editor subsystem can trigger
	 *  it when the registry finishes its async gather (the initial scan in
	 *  Start() only sees engine assets). */
	FString HandleRescan();

	/**
	 * The single source of truth for "which level viewport do the tools act on".
	 * GetLevelViewportClients()[0] is NOT reliably realized or sized — see the long note on the
	 * definition in BlueprintMCPHandlers_Screenshot.cpp. Public because the view-mode file's local
	 * helper needs it too; it is shared by the camera, view-mode and capture handlers so they all
	 * resolve the SAME viewport rather than silently acting on different ones.
	 */
	FLevelEditorViewportClient* ResolveSizedLevelViewportClient(FString& OutDiagnostic) const;

	// ----- Extension seam for optional sibling plugins -----

	/**
	 * An endpoint contributed by another module (e.g. the opt-in BlueprintMCPRiotCrowd plugin).
	 *
	 * CLAUDE-NOTE: this exists so optional features can add MCP endpoints WITHOUT forking the
	 * server, the router, the request queue, the game-thread marshalling or the undo-transaction
	 * wrapping. An external handler is dispatched through exactly the same path as a built-in one:
	 * queued off the HTTP thread, executed on the game thread by ProcessOneRequest(), and wrapped
	 * in a transaction when bIsMutation is set. Copying that machinery into a second plugin is how
	 * you end up with two subtly different request lifecycles.
	 */
	struct FExternalEndpoint
	{
		/** Full HTTP path, e.g. "/api/riot-spawn". */
		FString Route;
		/** HandlerMap dispatch key, e.g. "riot-spawn". Must be unique across all endpoints. */
		FString EndpointKey;
		/** Receives the request body; returns a JSON string. Runs on the GAME THREAD. */
		TFunction<FString(const FString& Body)> Handler;
		/** When true, ProcessOneRequest() wraps the call in an undo transaction. */
		bool bIsMutation = false;
		/** POST when true, GET when false. */
		bool bIsPost = true;
	};

	/**
	 * Contribute an endpoint. Must be called BEFORE Start() — typically from the contributing
	 * module's StartupModule(), which runs while modules load and therefore before the editor
	 * subsystem that owns the server is initialized. Registering after Start() logs a warning and
	 * the endpoint will not be routed, because the HTTP routes are bound once inside Start().
	 */
	// CLAUDE-NOTE: BLUEPRINTMCP_API on these three specifically, NOT on the whole class. The class
	// is otherwise internal to this module and exporting all of it would drag every handler
	// signature — many referencing editor-only types — into the DLL's export table for no reason.
	// Only the seam needs to be reachable from the optional riot plugin.
	BLUEPRINTMCP_API static void RegisterExternalEndpoint(FExternalEndpoint Endpoint);

	/** All endpoints contributed so far. */
	BLUEPRINTMCP_API static const TArray<FExternalEndpoint>& GetExternalEndpoints();

	/** True once Start() has bound routes; used to detect too-late registration. */
	BLUEPRINTMCP_API static bool HaveExternalEndpointsBeenBound();

private:
	// ----- TMap-based request dispatch -----
	using FRequestHandler = TFunction<FString(const TMap<FString, FString>&, const FString&)>;
	TMap<FString, FRequestHandler> HandlerMap;
	TSet<FString> MutationEndpoints;
	// CLAUDE-NOTE: widget mutations are deliberately EXCLUDED from undo transactions.
	// Recompiling a Widget Blueprint creates REINST_ objects whose WidgetTree references sit in
	// the transaction buffer and keep the old World alive, producing a fatal "World Leak" crash
	// in ReferenceChainSearch.cpp. Widget tools use snapshot/restore instead. This declaration and
	// its read site in ProcessOneRequest were both dropped by the auto-merge of
	// feature/describe-exposure-flags while the assignment survived — restored here.
	TSet<FString> WidgetMutationEndpoints;
	void RegisterHandlers();
	// ----- Queued request model -----
	struct FPendingRequest
	{
		FString Endpoint;
		TMap<FString, FString> QueryParams;
		FString Body;
		FHttpResultCallback OnComplete;
	};

	TQueue<TSharedPtr<FPendingRequest>> RequestQueue;

	// ----- Background tasks -----
	// CLAUDE-NOTE (2026-08-26): any queued endpoint accepts ?async=1 — the HTTP response returns a
	// taskId immediately and the actual work runs on a LATER ProcessOneRequest() tick with no client
	// socket held open. Motivation: save_all outlived the MCP client's 120s timeout, and a modal
	// dialog raised mid-operation froze the request loop while the client held a dead connection
	// (docs/ROADMAP-server-hardening.md item 2). /api/task-status is answered ON THE HTTP THREAD so
	// progress stays queryable even while the game thread is blocked inside a task — that is the
	// entire point; do not convert it to a queued handler.
	enum class EBackgroundTaskState : uint8 { Pending, Running, Done };
	struct FBackgroundTask
	{
		FString Id;
		FString Endpoint;
		TMap<FString, FString> QueryParams;
		FString Body;
		FString ResultJson;
		EBackgroundTaskState State = EBackgroundTaskState::Pending;
		FDateTime CreatedAt;
		FDateTime StartedAt;
		FDateTime EndedAt;
	};
	TMap<FString, TSharedPtr<FBackgroundTask>> Tasks; // guarded by TasksLock
	TArray<FString> TaskIdOrder;                      // creation order for eviction; guarded by TasksLock
	TQueue<FString> PendingTaskIds;                   // game thread only
	int32 TaskCounter = 0;                            // game thread only
	mutable FCriticalSection TasksLock;
	static constexpr int32 MaxRetainedTasks = 100;

	/** Invoke a HandlerMap endpoint with the usual mutation-transaction wrapping. Game thread only. */
	FString ExecuteEndpoint(const FString& Endpoint, const TMap<FString, FString>& QueryParams, const FString& Body);
	/** Thread-safe status read for /api/task-status (called from the HTTP thread). */
	FString HandleTaskStatus(const TMap<FString, FString>& Params);

	TArray<FAssetData> AllBlueprintAssets;
	TArray<FAssetData> AllMapAssets;
	TArray<FAssetData> AllMaterialAssets;
	TArray<FAssetData> AllMaterialInstanceAssets;
	TArray<FAssetData> AllMaterialFunctionAssets;
	int32 Port = 9847;
	bool bRunning = false;
	bool bIsEditor = false;

	// CLAUDE-NOTE: every route handler captures `this`, and the engine's HTTP router outlives this
	// object. Handles are tracked so Stop() and a failed Start() can unbind them; otherwise, after a
	// bind retry or BlueprintMCP.Restart, the router keeps calling a deleted server (BindRoute returns
	// null for an already-bound path, so the new server's handlers never replace the old ones).
	TSharedPtr<class IHttpRouter> HttpRouter;
	TArray<TSharedPtr<const struct FHttpRouteHandleInternal>> RouteHandles;
	int32 DuplicateRouteCount = 0;
	void UnbindAllRoutes();

	/** True if nothing else holds 127.0.0.1:InPort (a plain bind succeeds). */
	static bool IsPortFree(int32 InPort);

	// ----- Request handlers (read-only) -----
	FString HandleList(const TMap<FString, FString>& Params);
	FString HandleGetBlueprint(const TMap<FString, FString>& Params);
	FString HandleGetGraph(const TMap<FString, FString>& Params);
	FString HandleSearch(const TMap<FString, FString>& Params);
	FString HandleFindReferences(const TMap<FString, FString>& Params);
	FString HandleSearchByType(const TMap<FString, FString>& Params);

	// ----- Request handlers (write) -----
	FString HandleReplaceFunctionCalls(const FString& Body);
	FString HandleChangeVariableType(const FString& Body);
	FString HandleChangeFunctionParamType(const FString& Body);
	FString HandleRemoveFunctionParameter(const FString& Body);
	FString HandleDeleteAsset(const FString& Body);
	FString HandleDeleteNode(const FString& Body);
	FString HandleDuplicateNodes(const FString& Body);
	FString HandleAddNode(const FString& Body);
	FString HandleBuildGraph(const FString& Body);
	FString HandleGetGraphSpec(const TMap<FString, FString>& Params);
	FString HandleApplyGraphSpec(const FString& Body);
	FString HandleGetWidgetSpec(const TMap<FString, FString>& Params);
	FString HandleApplyWidgetSpec(const FString& Body);
	FString HandleWriteWidgetAnimation(const FString& Body);
	FString HandleWidgetPreview(const FString& Body);
	FString HandleMetaSoundNodes(const TMap<FString, FString>& Params);
	FString HandleGetMetaSoundSpec(const TMap<FString, FString>& Params);
	FString HandleRenderSound(const FString& Body);
	FString HandleGetBehaviorTree(const TMap<FString, FString>& Params);
	FString HandleApplyBehaviorTree(const FString& Body);
	FString HandleListBehaviorTreeNodes(const TMap<FString, FString>& Params);
	FString HandleBlackboard(const FString& Body);
	FString HandleGameplayTags(const FString& Body);
	FString HandleProjectSettings(const FString& Body);
	FString HandleEditEnum(const FString& Body);
	FString HandlePhysicsAsset(const FString& Body);
	FString HandlePieInput(const FString& Body);
	FString HandleGameplayAbility(const FString& Body);
	FString HandleGameplayCue(const FString& Body);
	FString EditGasBlueprint(const FString& Body, UClass* Base, const TCHAR* Kind);
	FString HandleEditStruct(const FString& Body);
	FString HandleTexturePixels(const FString& Body);
	FString HandleEnvQuery(const FString& Body);
	FString HandleGasInfo(const TMap<FString, FString>& Params);
	FString HandleGameplayEffect(const FString& Body);
	FString HandleRenameAsset(const FString& Body);

	// ----- Validation (read-only, no save) -----
	FString HandleValidateBlueprint(const FString& Body);
	FString HandleValidateAllBlueprints(const FString& Body);

	// ----- Pin manipulation (write) -----
	FString HandleConnectPins(const FString& Body);
	FString HandleDisconnectPin(const FString& Body);
	FString HandleRefreshAllNodes(const FString& Body);
	FString HandleSetPinDefault(const FString& Body);
	FString HandleMoveNode(const FString& Body);
	FString HandleGetNodeComment(const FString& Body);
	FString HandleSetNodeComment(const FString& Body);

	// ----- Pin introspection (read-only) -----
	FString HandleGetPinInfo(const FString& Body);
	FString HandleCheckPinCompatibility(const FString& Body);

	// ----- Class/function discovery (read-only) -----
	FString HandleListClasses(const FString& Body);
	FString HandleListFunctions(const FString& Body);
	FString HandleListProperties(const FString& Body);

	// ----- Struct node manipulation (write) -----
	FString HandleChangeStructNodeType(const FString& Body);

	// ----- Reparent -----
	FString HandleReparentBlueprint(const FString& Body);

	// ----- Create -----
	FString HandleCreateBlueprint(const FString& Body);
	FString HandleCreateGraph(const FString& Body);

	// ----- User-defined types -----
	FString HandleCreateStruct(const FString& Body);
	FString HandleCreateEnum(const FString& Body);
	FString HandleAddStructProperty(const FString& Body);
	FString HandleRemoveStructProperty(const FString& Body);

	// ----- Asset creation beyond Blueprints (#26) -----
	FString HandleCreateDataTable(const FString& Body);
	FString HandleCreateCurveTable(const FString& Body);
	FString HandleCreateDataAsset(const FString& Body);

	// ----- Profiling (minimal frame-timing snapshot) -----
	FString HandleGetFrameTiming(const FString& Body);

	// ----- Graph manipulation -----
	FString HandleDeleteGraph(const FString& Body);
	FString HandleRenameGraph(const FString& Body);

	// ----- Variables -----
	FString HandleAddVariable(const FString& Body);
	FString HandleRemoveVariable(const FString& Body);
	FString HandleSetVariableMetadata(const FString& Body);

	// ----- Interfaces -----
	FString HandleAddInterface(const FString& Body);
	FString HandleRemoveInterface(const FString& Body);
	FString HandleListInterfaces(const FString& Body);

	// ----- Event Dispatchers -----
	FString HandleAddEventDispatcher(const FString& Body);
	FString HandleListEventDispatchers(const FString& Body);

	// ----- Function Parameters -----
	FString HandleAddFunctionParameter(const FString& Body);

	// ----- Components -----
	FString HandleAddComponent(const FString& Body);
	FString HandleRemoveComponent(const FString& Body);
	FString HandleListComponents(const FString& Body);

	// ----- Property defaults -----
	FString HandleSetBlueprintDefault(const FString& Body);

	// ----- Diagnostic -----
	FString HandleTestSave(const TMap<FString, FString>& Params);

	// ----- Skeleton inspection (read-only) -----
	FString HandleGetSkeleton(const TMap<FString, FString>& Params);

	// ----- Skeleton mutation -----
	FString HandleAddSkeletonSocket(const FString& Body);
	FString HandleRemoveSkeletonSocket(const FString& Body);
	FString HandleCopySkeletonSockets(const FString& Body);
	FString HandleMontageRead(const FString& Body);
	FString HandleMontageEdit(const FString& Body);

	// ----- Groom binding rebuild -----
	FString HandleRebuildGroomBindings(const FString& Body);

	// ----- Snapshot / Safety tools (write) -----
	FString HandleSnapshotGraph(const FString& Body);
	FString HandleDiffGraph(const FString& Body);
	FString HandleRestoreGraph(const FString& Body);
	FString HandleFindDisconnectedPins(const FString& Body);
	FString HandleAnalyzeRebuildImpact(const FString& Body);

	// ----- Cross-Blueprint comparison (read-only) -----
	FString HandleDiffBlueprints(const FString& Body);

	// ----- Material read-only handlers (Phase 1) -----
	FString HandleListMaterials(const TMap<FString, FString>& Params);
	FString HandleGetMaterial(const TMap<FString, FString>& Params);
	FString HandleGetMaterialGraph(const TMap<FString, FString>& Params);
	FString HandleDescribeMaterial(const FString& Body);
	FString HandleSearchMaterials(const TMap<FString, FString>& Params);
	FString HandleFindMaterialReferences(const FString& Body);

	// ----- Material mutation handlers (Phase 2) -----
	FString HandleCreateMaterial(const FString& Body);
	FString HandleSetMaterialProperty(const FString& Body);
	FString HandleAddMaterialExpression(const FString& Body);
	FString HandleDeleteMaterialExpression(const FString& Body);
	FString HandleConnectMaterialPins(const FString& Body);
	FString HandleDisconnectMaterialPin(const FString& Body);
	FString HandleSetExpressionValue(const FString& Body);
	FString HandleSetMaterialScalarDefault(const FString& Body);
	FString HandleMoveMaterialExpression(const FString& Body);

	// ----- Material instance handlers (Phase 3) -----
	FString HandleCreateMaterialInstance(const FString& Body);
	FString HandleSetMaterialInstanceParameter(const FString& Body);
	FString HandleGetMaterialInstanceParameters(const TMap<FString, FString>& Params);
	FString HandleReparentMaterialInstance(const FString& Body);

	// ----- Material function handlers (Phase 4) -----
	FString HandleListMaterialFunctions(const TMap<FString, FString>& Params);
	FString HandleGetMaterialFunction(const TMap<FString, FString>& Params);
	FString HandleCreateMaterialFunction(const FString& Body);

	// ----- Material validation -----
	FString HandleValidateMaterial(const FString& Body);

	// ----- Material snapshot/diff/restore (Phase 5) -----
	FString HandleSnapshotMaterialGraph(const FString& Body);
	FString HandleDiffMaterialGraph(const FString& Body);
	FString HandleRestoreMaterialGraph(const FString& Body);

	// ----- Console command execution -----
	FString HandleExecCommand(const FString& Body);

	// ----- Python execution bridge -----
	FString HandleRunPython(const FString& Body);

	// ----- PCG graph authoring (user parameters + override-pin binding) -----
	// CLAUDE-NOTE: implemented in BlueprintMCPHandlers_PCG.cpp; needed because the reflected Python API
	// can't add graph user-parameters or wire override pins. Enables native parameter-driven PCG graphs.
	FString HandlePcgAddUserParam(const FString& Body);
	FString HandlePcgListUserParams(const FString& Body);
	FString HandlePcgRemoveUserParam(const FString& Body);
	FString HandlePcgSetUserParam(const FString& Body);
	FString HandlePcgBindOverride(const FString& Body);

	// ----- Groom Binding asset handlers -----
	FString HandleListGroomBindings(const TMap<FString, FString>& Params);
	FString HandleDuplicateGroomBinding(const FString& Body);
	FString HandleSetGroomBindingTargetMesh(const FString& Body);

	// ----- Niagara handlers (Tier 1: asset creation + introspection) -----
	FString HandleCreateNiagaraSystem(const FString& Body);
	FString HandleCreateNiagaraEmitter(const FString& Body);
	FString HandleAddEmitterToSystem(const FString& Body);
	FString HandleListNiagaraSystems(const TMap<FString, FString>& Params);
	FString HandleGetNiagaraSystemSummary(const FString& Body);
	FString HandleGetNiagaraEmitterSummary(const FString& Body);

	// ----- Niagara handlers (Tier 2: stack authoring) -----
	FString HandleAddNiagaraModule(const FString& Body);
	FString HandleAddNiagaraRenderer(const FString& Body);
	FString HandleSetModuleInput(const FString& Body);
	FString HandleSetSystemModuleInput(const FString& Body);
	FString HandleAddUserParameter(const FString& Body);
	FString HandleSetUserParameterDefault(const FString& Body);
	FString HandleListModuleLibrary(const TMap<FString, FString>& Params);
	FString HandleSetEmitterSimTarget(const FString& Body);
	FString HandleRemoveNiagaraRenderer(const FString& Body);
	FString HandleRemoveUserParameter(const FString& Body);
	FString HandleRemoveEmitterFromSystem(const FString& Body);
	FString HandleListEmitterModules(const FString& Body);
	FString HandleListModuleInputs(const FString& Body);
	FString HandleSetRendererProperty(const FString& Body);

	// ----- Animation Blueprint handlers -----
	FString HandleCreateAnimBlueprint(const FString& Body);
	FString HandleAddAnimState(const FString& Body);
	FString HandleRemoveAnimState(const FString& Body);
	FString HandleAddAnimTransition(const FString& Body);
	FString HandleSetTransitionRule(const FString& Body);
	FString HandleAddAnimNode(const FString& Body);
	FString HandleSetAnimNodeProperties(const FString& Body);
	FString HandleAddStateMachine(const FString& Body);
	FString HandleSetStateAnimation(const FString& Body);
	FString HandleListMirrorTableRows(const FString& Body);
	FString HandleSetMirrorTableRows(const FString& Body);
	FString HandleRemoveMirrorTableRows(const FString& Body);
	FString HandleCreateMirrorTable(const FString& Body);
	FString HandleSetBlendProfile(const FString& Body);
	FString HandleListAnimSlots(const FString& Body);
	FString HandleListSyncGroups(const FString& Body);
	FString HandleCreateBlendSpace(const FString& Body);
	FString HandleSetBlendSpaceSamples(const FString& Body);
	FString HandleSetStateBlendSpace(const FString& Body);

	// ----- Level / actor handlers (extracted into BlueprintMCPHandlers_Level.cpp) -----
	FString HandleGetCurrentLevel(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleGetSelectedActors(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleListActors(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleGetActorProperties(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleSetActorTransform(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleSetActorProperty(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleSpawnActor(const TMap<FString, FString>& Params, const FString& Body);
	FString HandleDeleteActor(const TMap<FString, FString>& Params, const FString& Body);

	// ----- Level actor manipulation (BlueprintMCPHandlers_LevelActors.cpp) -----
	FString HandleAttachActor(const FString& Body);
	FString HandleDetachActor(const FString& Body);
	FString HandleDuplicateActor(const FString& Body);
	FString HandleRenameActor(const FString& Body);

	// ----- Actor query / spatial / state -----
	FString HandleFindActorsByTag(const FString& Body);
	FString HandleFindActorsByClass(const FString& Body);
	FString HandleFindActorsInRadius(const FString& Body);
	FString HandleGetActorBounds(const FString& Body);
	FString HandleSetActorTags(const FString& Body);
	FString HandleSetActorMobility(const FString& Body);
	FString HandleSetActorVisibility(const FString& Body);
	FString HandleSetActorPhysics(const FString& Body);
	FString HandleRaycast(const FString& Body);

	// ----- Editor selection -----
	FString HandleGetEditorSelection(const FString& Body);
	FString HandleSetEditorSelection(const FString& Body);
	FString HandleClearSelection(const FString& Body);

	// ----- Editor UI (Slate) -----
	FString HandleUIFind(const FString& Body);
	FString HandleUIClick(const FString& Body);
	FString HandleUISetText(const FString& Body);

	// ----- PIE control + runtime queries -----
	FString HandleStartPIE(const FString& Body);
	FString HandleStopPIE(const FString& Body);
	FString HandleIsPIERunning(const FString& Body);
	FString HandlePIEPause(const FString& Body);
	FString HandlePIEGetPlayerTransform(const FString& Body);
	FString HandlePIETeleportPlayer(const FString& Body);
	FString HandlePIEQueryActors(const FString& Body);

	// ----- Viewport / camera / view mode -----
	FString HandleGetViewportCamera(const FString& Body);
	FString HandleSetViewportCamera(const FString& Body);
	FString HandleSetViewMode(const FString& Body);
	FString HandleSetShowFlags(const FString& Body);
	FString HandleSetViewportType(const FString& Body);
	FString HandleSetRealtimeRendering(const FString& Body);
	FString HandleSetGameView(const FString& Body);
	FString HandleTakeScreenshot(const FString& Body);
	FString HandleTakeHighResScreenshot(const FString& Body);
	FString HandleCaptureView(const FString& Body);
	FString HandleScreenshotGraph(const FString& Body);
	FString HandleViewportCapture(const FString& Body);
	FString HandleSceneDigest(const FString& Body);

	/** Capture variant of the viewport resolver: falls back to a non-level active viewport. */
	FViewport* ResolveCaptureViewport(FLevelEditorViewportClient*& OutClient, FString& OutDiagnostic) const;

	// Lighting
	FString HandleListLights(const FString& Body);
	FString HandleSpawnLight(const FString& Body);
	FString HandleSetLightProperty(const FString& Body);
	FString HandleGetRendererState(const FString& Body);
	FString HandleSetRendererMode(const FString& Body);
	FString HandleConfigurePostProcess(const FString& Body);
	FString HandleSpawnSky(const FString& Body);
	FString HandleValidateLighting(const FString& Body);

	// Level open / create
	FString HandleOpenLevel(const FString& Body);
	FString HandleNewLevel(const FString& Body);
	FString ResolveMapAssetPath(const FString& NameOrPath) const;
	bool ApplyLightProperties(AActor* Actor, const TSharedPtr<FJsonObject>& Json,
		TArray<FString>& OutApplied, FString& OutError);

	// ----- Output log / undo-redo / editor utils -----
	FString HandleGetOutputLog(const FString& Body);
	FString HandleClearOutputLog(const FString& Body);
	FString HandleUndo(const FString& Body);
	FString HandleRedo(const FString& Body);
	FString HandleBeginTransaction(const FString& Body);
	FString HandleEndTransaction(const FString& Body);
	FString HandleResetTransactionBuffer(const FString& Body);
	FString HandleFocusActor(const FString& Body);
	FString HandleEditorNotification(const FString& Body);
	FString HandleSaveAll(const FString& Body);
	FString HandleGetDirtyPackages(const FString& Body);

	// ----- Widgets (UMG) -----
	FString HandleListWidgetTree(const FString& Body);
	FString HandleGetWidgetProperties(const FString& Body);
	FString HandleAddWidget(const FString& Body);
	FString HandleRemoveWidget(const FString& Body);
	FString HandleSetWidgetProperty(const FString& Body);
	FString HandleMoveWidget(const FString& Body);
	FString HandleCreateWidgetBlueprint(const FString& Body);
	FString HandleBindWidgetEvent(const FString& Body);

	// ----- Console variables -----
	FString HandleGetCVar(const FString& Body);
	FString HandleSetCVar(const FString& Body);
	// Landscape heightmap import/export through edit layers (BlueprintMCPHandlers_Landscape.cpp)
	FString HandleLandscapeImportHeightmap(const FString& Body);
	FString HandleLandscapeExportHeightmap(const FString& Body);
	FString HandleListCVars(const FString& Body);

	// ----- Sublevels -----
	FString HandleGetLevelInfo(const FString& Body);
	FString HandleListSublevels(const FString& Body);
	FString HandleLoadSublevel(const FString& Body);
	FString HandleUnloadSublevel(const FString& Body);

	// ----- Content browser -----
	FString HandleNavigateContentBrowser(const FString& Body);
	FString HandleOpenAssetEditor(const FString& Body);

	// ----- Serialization -----
	TSharedRef<FJsonObject> SerializeBlueprint(UBlueprint* BP);
	TSharedPtr<FJsonObject> SerializeGraph(UEdGraph* Graph);
	TSharedPtr<FJsonObject> SerializeNode(UEdGraphNode* Node);
	TSharedPtr<FJsonObject> SerializePin(UEdGraphPin* Pin);
	TSharedPtr<FJsonObject> SerializeMaterialExpression(UMaterialExpression* Expression);
	FString JsonToString(TSharedRef<FJsonObject> JsonObj);

	// ----- Helpers -----
	FAssetData* FindAnyAsset(const FString& NameOrPath);
	FAssetData* FindBlueprintAsset(const FString& NameOrPath);
	FAssetData* FindMapAsset(const FString& NameOrPath);
	UBlueprint* LoadBlueprintByName(const FString& NameOrPath, FString& OutError);
	UWidgetBlueprint* LoadWidgetBlueprintByName(const FString& NameOrPath, FString& OutError);
	/** Run Edit in one transaction, compile, and keep + save it only if nothing went wrong; else undo it and prove it. */
	void GuardedWidgetEdit(UWidgetBlueprint* BP, const FString& Title, bool bDryRun,
		TFunctionRef<void(TArray<TSharedPtr<FJsonValue>>& OutProblems)> Edit, const TSharedRef<FJsonObject>& Result);
	UEdGraphNode* FindNodeByGuid(UBlueprint* BP, const FString& GuidString, UEdGraph** OutGraph = nullptr);
	TSharedPtr<FJsonObject> ParseBodyJson(const FString& Body);
	FString MakeErrorJson(const FString& Message);
	// CLAUDE-NOTE: scoped-down version of "TResult<T> + centralized error codes" — establishes a
	// machine-stable "errorCode" field (see MCPErrorCodes namespace below) for the TS layer to
	// branch on instead of string-matching free-text error messages, WITHOUT retrofitting the
	// ~150 existing handlers (too large/invasive to do unscoped — see memory). Used only by
	// handlers added in this pass: CreateDataTable/CreateCurveTable/CreateDataAsset,
	// ScreenshotGraph, BindWidgetEvent, and the CallDispatcher/cross-BP-VariableGet additions to
	// HandleAddNode. Existing handlers are untouched and keep returning bare "error" strings.
	FString MakeErrorJson(const FString& Message, const FString& ErrorCode);
	bool SaveBlueprintPackage(UBlueprint* BP);
	static FString UrlDecode(const FString& EncodedString);

	// ----- Level / actor helpers (BlueprintMCPHandlers_Level.cpp) -----
	AActor* FindActorByLabel(UWorld* World, const FString& Label);
	bool SaveLevelPackage(ULevel* Level);

	// ----- Material helpers -----
	/** Ensure that Material->MaterialGraph exists (creates it on demand for commandlet mode). */
	void EnsureMaterialGraph(UMaterial* Material);
	FAssetData* FindMaterialAsset(const FString& NameOrPath);
	UMaterial* LoadMaterialByName(const FString& NameOrPath, FString& OutError);
	FAssetData* FindMaterialInstanceAsset(const FString& NameOrPath);
	UMaterialInstanceConstant* LoadMaterialInstanceByName(const FString& NameOrPath, FString& OutError);
	FAssetData* FindMaterialFunctionAsset(const FString& NameOrPath);
	UMaterialFunction* LoadMaterialFunctionByName(const FString& NameOrPath, FString& OutError);
	bool SaveMaterialPackage(UMaterial* Material);
	bool SaveGenericPackage(UObject* Asset);

	// ----- Type resolution -----
	bool ResolveTypeFromString(const FString& TypeName, FEdGraphPinType& OutPinType, FString& OutError);
	static UClass* FindClassByName(const FString& ClassName);

	// ----- Snapshot storage -----
	TMap<FString, FGraphSnapshot> Snapshots;
	TMap<FString, FGraphSnapshot> MaterialSnapshots;
	static const int32 MaxSnapshots = 50;

	// Snapshot helpers
	FString GenerateSnapshotId(const FString& BlueprintName);
	FGraphSnapshotData CaptureGraphSnapshot(UEdGraph* Graph);
	void PruneOldSnapshots();
	bool SaveSnapshotToDisk(const FString& SnapshotId, const FGraphSnapshot& Snapshot);
	bool LoadSnapshotFromDisk(const FString& SnapshotId, FGraphSnapshot& OutSnapshot);
};
