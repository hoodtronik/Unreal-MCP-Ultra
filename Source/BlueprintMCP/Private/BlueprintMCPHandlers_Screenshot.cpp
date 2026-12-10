#include "BlueprintMCPServer.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Blueprint.h"
#include "LevelEditorViewport.h"
#include "UnrealClient.h"
#include "HighResScreenshot.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ImageUtils.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "GraphEditor.h"
#include "SGraphPanel.h"
#include "Widgets/SVirtualWindow.h"
#include "Slate/WidgetRenderer.h"
#include "Layout/WidgetPath.h"
#include "Engine/TextureRenderTarget2D.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Misc/Base64.h"
#include "Misc/Crc.h"
#include "Misc/Parse.h"
#include "Misc/App.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "GameFramework/Actor.h"
#include "Selection.h"
#include "FileHelpers.h"
#include "UObject/Package.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/SceneCapture2D.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "RenderingThread.h"
#include "Animation/WidgetAnimation.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/TextBlock.h"
#include "ContentStreaming.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/SOverlay.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditorUtils.h"

// ============================================================
// HandleTakeScreenshot — capture a viewport screenshot
// ============================================================

// CLAUDE-NOTE: GEditor->GetLevelViewportClients()[0] is NOT reliably a realized, sized viewport.
// The array holds every level viewport client, including ones that are not currently laid out
// (hidden panes of a split layout, clients for tabs that are not the active one), and those report
// GetSizeXY() as 0x0. Verified live 2026-07-27 against TestProject56: the editor window was open
// and visible, yet index 0 had zero dimensions, so both take_screenshot and viewport_capture failed
// with "Viewport has invalid dimensions". The graph capture path was unaffected because
// FWidgetRenderer never touches a level viewport.
//
// This is a MEMBER rather than a file-local helper because index 0 was assumed in five separate
// places — camera get/set, the view-mode helper behind set_view_mode / set_show_flags /
// set_realtime_rendering / set_game_view / set_viewport_type, take_high_res_screenshot, and the two
// capture paths. Beyond each being individually wrong when index 0 is unrealized, having capture
// resolve one viewport while set_view_mode resolved another meant those tools could silently act on
// a viewport nobody was looking at, and report success for it. One resolver keeps them consistent.
//
// Prefers the active viewport, else the first with a real size. The diagnostic lists what was found
// so a failure says WHY rather than restating the symptom.
FLevelEditorViewportClient* FBlueprintMCPServer::ResolveSizedLevelViewportClient(FString& OutDiagnostic) const
{
	if (!GEditor)
	{
		OutDiagnostic = TEXT("no editor");
		return nullptr;
	}

	FViewport* const ActiveViewport = GEditor->GetActiveViewport();
	FLevelEditorViewportClient* FallbackClient = nullptr;
	TArray<FString> Seen;

	for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
	{
		if (!Client || !Client->Viewport)
		{
			Seen.Add(TEXT("<no viewport>"));
			continue;
		}

		const FIntPoint Size = Client->Viewport->GetSizeXY();
		Seen.Add(FString::Printf(TEXT("%dx%d"), Size.X, Size.Y));

		if (Size.X <= 0 || Size.Y <= 0)
		{
			continue;
		}

		// An exact match on the active viewport is the one the user is looking at.
		if (Client->Viewport == ActiveViewport)
		{
			return Client;
		}
		if (!FallbackClient)
		{
			FallbackClient = Client;
		}
	}

	if (!FallbackClient)
	{
		OutDiagnostic = Seen.Num() > 0
			? FString::Printf(TEXT("%d level viewport client(s), sizes: %s"), Seen.Num(), *FString::Join(Seen, TEXT(", ")))
			: TEXT("no level viewport clients at all");
	}
	return FallbackClient;
}

FViewport* FBlueprintMCPServer::ResolveCaptureViewport(
	FLevelEditorViewportClient*& OutClient, FString& OutDiagnostic) const
{
	OutClient = ResolveSizedLevelViewportClient(OutDiagnostic);
	if (OutClient)
	{
		return OutClient->Viewport;
	}

	// The active viewport may not belong to a level editor client at all (a Blueprint or material
	// preview, say). Better a real frame than none, but there is no client to invalidate through.
	if (GEditor)
	{
		if (FViewport* ActiveViewport = GEditor->GetActiveViewport())
		{
			const FIntPoint Size = ActiveViewport->GetSizeXY();
			if (Size.X > 0 && Size.Y > 0)
			{
				return ActiveViewport;
			}
		}
	}
	return nullptr;
}

FString FBlueprintMCPServer::HandleTakeScreenshot(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."));
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: take_screenshot()"));

	if (!bIsEditor)
	{
		return MakeErrorJson(TEXT("take_screenshot requires editor mode."));
	}

	if (!GEditor)
	{
		return MakeErrorJson(TEXT("Editor not available."));
	}

	FString Filename;
	if (!Json->TryGetStringField(TEXT("filename"), Filename) || Filename.IsEmpty())
	{
		Filename = FString::Printf(TEXT("Screenshot_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
	}

	// Ensure .png extension
	if (!Filename.EndsWith(TEXT(".png")))
	{
		Filename += TEXT(".png");
	}

	// Output directory
	FString OutputDir = FPaths::ProjectSavedDir() / TEXT("Screenshots");
	FString FullPath = OutputDir / Filename;

	// Prefer the PIE game viewport when playing — that's where gameplay (and the
	// framing component) actually renders. Falls back to the editor level viewport.
	FViewport* Viewport = nullptr;
	if (GEditor->PlayWorld && GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
	{
		Viewport = GEngine->GameViewport->Viewport;
	}
	else
	{
		FLevelEditorViewportClient* Client = nullptr;
		FString Diagnostic;
		Viewport = ResolveCaptureViewport(Client, Diagnostic);
		if (!Viewport)
		{
			return MakeErrorJson(FString::Printf(
				TEXT("No level editor viewport with a usable size (%s). Make sure a Level Editor ")
				TEXT("viewport tab is open and visible."), *Diagnostic));
		}
	}

	// Read pixels from viewport
	TArray<FColor> Bitmap;
	int32 Width = Viewport->GetSizeXY().X;
	int32 Height = Viewport->GetSizeXY().Y;

	if (Width <= 0 || Height <= 0)
	{
		return MakeErrorJson(TEXT("Viewport has invalid dimensions."));
	}

	bool bReadSuccess = Viewport->ReadPixels(Bitmap);
	if (!bReadSuccess || Bitmap.Num() == 0)
	{
		return MakeErrorJson(TEXT("Failed to read pixels from viewport."));
	}

	// Save as PNG (PNGCompressImageArray requires TArray64 in UE 5.7)
	TArray64<uint8> PngData;
	FImageUtils::PNGCompressImageArray(Width, Height, Bitmap, PngData);

	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	PlatformFile.CreateDirectoryTree(*OutputDir);

	bool bSaved = FFileHelper::SaveArrayToFile(PngData, *FullPath);
	if (!bSaved)
	{
		return MakeErrorJson(FString::Printf(TEXT("Failed to save screenshot to '%s'."), *FullPath));
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("filename"), Filename);
	Result->SetStringField(TEXT("fullPath"), FullPath);
	Result->SetNumberField(TEXT("width"), Width);
	Result->SetNumberField(TEXT("height"), Height);

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Screenshot saved to '%s' (%dx%d)"), *FullPath, Width, Height);

	return JsonToString(Result);
}

// ============================================================
// HandleTakeHighResScreenshot — capture a high-resolution screenshot
// ============================================================

FString FBlueprintMCPServer::HandleTakeHighResScreenshot(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."));
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: take_high_res_screenshot()"));

	if (!bIsEditor)
	{
		return MakeErrorJson(TEXT("take_high_res_screenshot requires editor mode."));
	}

	if (!GEditor)
	{
		return MakeErrorJson(TEXT("Editor not available."));
	}

	double ResMultiplier = 2.0;
	Json->TryGetNumberField(TEXT("resolutionMultiplier"), ResMultiplier);
	if (ResMultiplier < 1.0) ResMultiplier = 1.0;
	if (ResMultiplier > 8.0) ResMultiplier = 8.0;

	FString Filename;
	if (!Json->TryGetStringField(TEXT("filename"), Filename) || Filename.IsEmpty())
	{
		Filename = FString::Printf(TEXT("HighRes_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
	}

	if (!Filename.EndsWith(TEXT(".png")))
	{
		Filename += TEXT(".png");
	}

	FString OutputDir = FPaths::ProjectSavedDir() / TEXT("Screenshots");
	FString FullPath = OutputDir / Filename;

	FString ViewportDiagnostic;
	FLevelEditorViewportClient* ViewportClient = ResolveSizedLevelViewportClient(ViewportDiagnostic);
	if (!ViewportClient || !ViewportClient->Viewport)
	{
		return MakeErrorJson(FString::Printf(
			TEXT("No level editor viewport with a usable size (%s). Make sure a Level Editor ")
			TEXT("viewport tab is open and visible."), *ViewportDiagnostic));
	}

	// Configure high-res screenshot settings
	FHighResScreenshotConfig& Config = GetHighResScreenshotConfig();
	Config.SetResolution(
		ViewportClient->Viewport->GetSizeXY().X,
		ViewportClient->Viewport->GetSizeXY().Y,
		ResMultiplier
	);
	Config.SetFilename(FullPath);
	Config.bMaskEnabled = false;

	// Request the screenshot
	ViewportClient->Viewport->TakeHighResScreenShot();

	int32 FinalWidth = FMath::CeilToInt(ViewportClient->Viewport->GetSizeXY().X * ResMultiplier);
	int32 FinalHeight = FMath::CeilToInt(ViewportClient->Viewport->GetSizeXY().Y * ResMultiplier);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("filename"), Filename);
	Result->SetStringField(TEXT("fullPath"), FullPath);
	Result->SetNumberField(TEXT("resolutionMultiplier"), ResMultiplier);
	Result->SetNumberField(TEXT("estimatedWidth"), FinalWidth);
	Result->SetNumberField(TEXT("estimatedHeight"), FinalHeight);
	Result->SetStringField(TEXT("note"), TEXT("High-res screenshot is captured asynchronously. The file may take a moment to appear on disk."));

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: High-res screenshot requested at %dx multiplier -> '%s'"), (int32)ResMultiplier, *FullPath);

	return JsonToString(Result);
}

// ============================================================
// HandleScreenshotGraph — render a Blueprint graph (not the 3D viewport) to PNG
// ============================================================
// CLAUDE-NOTE: github.com/mirno-ehf/ue5-mcp#65. Renders an SGraphEditor off-screen via
// FWidgetRenderer/SVirtualWindow — the same headless-safe mechanism UE's own Content Browser
// thumbnail renderers use (WidgetBlueprintThumbnailRenderer.cpp), not FWidgetSnapshotService
// (which only captures already-visible native OS windows and can't target a widget built on the
// fly). No live Blueprint Editor tab is required — AssetEditorToolkit is left unset. SEH-wrapped
// since this is genuinely novel Slate/rendering code in this codebase with no prior art to lean on.

namespace
{
	// CLAUDE-NOTE: returns the raw FColor bitmap rather than compressed PNG bytes so callers can
	// downscale BEFORE compressing. viewport_capture asks for small (384-512px) frames, and
	// PNG-compressing 1600x1200 only to throw the pixels away costs ~10x what compressing the
	// already-downscaled image does. HandleScreenshotGraph compresses at full size as before.
	bool RenderGraphToBitmapInner(UEdGraph* EdGraph, int32 Width, int32 Height, TArray<FColor>& OutBitmap)
	{
		TSharedRef<SGraphEditor> GraphEditorWidget = SNew(SGraphEditor)
			.GraphToEdit(EdGraph)
			.IsEditable(false)
			.DisplayAsReadOnly(true);

		// CLAUDE-NOTE: SGraphPanel only builds its child SGraphNode widgets reactively, in
		// SGraphPanel::Update() — fired off the OnGraphChanged delegate or a Tick's deferred-update
		// flag, never from Construct() itself. With no running Slate app tick loop driving this
		// off-screen SVirtualWindow, Update() would never run on its own and the panel stays
		// permanently empty (verified live: zoom/pan changed correctly but the canvas stayed blank
		// with 0 node widgets). Force it explicitly before layout/paint.
		if (SGraphPanel* GraphPanel = GraphEditorWidget->GetGraphPanel())
		{
			GraphPanel->Update();
		}

		GraphEditorWidget->SlatePrepass(1.0f);

		// CLAUDE-NOTE: SGraphPanel's ZoomToFit() only *schedules* the fit — it registers a Slate
		// ActiveTimer that interpolates view offset/zoom across several real application ticks
		// (SNodePanel::HandleZoomToFit). There's no window and no running Slate app tick loop here
		// (FWidgetRenderer draws this SVirtualWindow exactly once with DeltaTime=0), so the timer
		// never advances and the capture came out at the default 1:1 view showing nothing (verified
		// live against a 6-node test graph). Compute the fit ourselves from node positions and set
		// the view synchronously with SetViewLocation instead.
		float MinX = TNumericLimits<float>::Max();
		float MinY = TNumericLimits<float>::Max();
		float MaxX = TNumericLimits<float>::Lowest();
		float MaxY = TNumericLimits<float>::Lowest();
		bool bHasNodes = false;
		for (UEdGraphNode* Node : EdGraph->Nodes)
		{
			if (!Node)
			{
				continue;
			}
			bHasNodes = true;
			MinX = FMath::Min(MinX, Node->GetNodePosX());
			MinY = FMath::Min(MinY, Node->GetNodePosY());
			// Real node widths aren't known until laid out; a generous minimum keeps single-node
			// graphs from zooming in absurdly tight.
			MaxX = FMath::Max(MaxX, Node->GetNodePosX() + FMath::Max(Node->GetWidth(), 250.0f));
			MaxY = FMath::Max(MaxY, Node->GetNodePosY() + FMath::Max(Node->GetHeight(), 150.0f));
		}

		if (bHasNodes)
		{
			constexpr float Padding = 100.0f;
			MinX -= Padding; MinY -= Padding; MaxX += Padding; MaxY += Padding;
			const float BoundsWidth = FMath::Max(MaxX - MinX, 1.0f);
			const float BoundsHeight = FMath::Max(MaxY - MinY, 1.0f);
			const float FitZoom = FMath::Min((float)Width / BoundsWidth, (float)Height / BoundsHeight);
			const float ZoomAmount = FMath::Clamp(FitZoom, 0.1f, 1.0f);
			// CLAUDE-NOTE: SGraphEditor::GetViewLocation() returns GraphPanel->GetViewOffset()
			// verbatim, and SGraphPanel::GraphCoordToPanelCoord() is (GraphCoord - ViewOffset) *
			// Zoom — so "Location" is the graph-space coordinate that lands at the viewport's
			// TOP-LEFT corner, not the center. Passing the bounds' center here (an earlier attempt)
			// left the actual nodes off-screen to the bottom-right; verified live before landing on
			// this fix. Pass the padded bounds' top-left instead.
			GraphEditorWidget->SetViewLocation(FVector2D(MinX, MinY), ZoomAmount);
		}

		FWidgetRenderer Renderer(/*bUseGammaCorrection=*/true);
		UTextureRenderTarget2D* RenderTarget = Renderer.DrawWidget(GraphEditorWidget, FVector2D(Width, Height));
		if (!RenderTarget)
		{
			return false;
		}

		FRenderTarget* RTResource = RenderTarget->GameThread_GetRenderTargetResource();
		if (!RTResource)
		{
			return false;
		}

		if (!RTResource->ReadPixels(OutBitmap) || OutBitmap.Num() == 0)
		{
			return false;
		}

		return true;
	}
}

int32 TryRenderGraphToBitmapSEH(UEdGraph* EdGraph, int32 Width, int32 Height, TArray<FColor>* OutBitmap, bool* bOutSuccess)
{
	__try
	{
		*bOutSuccess = RenderGraphToBitmapInner(EdGraph, Width, Height, *OutBitmap);
		return 0;
	}
	__except (1)
	{
		*bOutSuccess = false;
		return -1;
	}
}

FString FBlueprintMCPServer::HandleScreenshotGraph(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."));
	}

	FString BlueprintName = Json->GetStringField(TEXT("blueprint"));
	FString GraphName = Json->GetStringField(TEXT("graph"));
	if (BlueprintName.IsEmpty() || GraphName.IsEmpty())
	{
		return MakeErrorJson(TEXT("Missing required fields: blueprint, graph"), MCPErrorCodes::InvalidInput);
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: screenshot_graph('%s', '%s')"), *BlueprintName, *GraphName);

	if (!bIsEditor)
	{
		return MakeErrorJson(TEXT("screenshot_graph requires editor mode."));
	}

	FString LoadError;
	UBlueprint* BP = LoadBlueprintByName(BlueprintName, LoadError);
	if (!BP)
	{
		return MakeErrorJson(LoadError);
	}

	TArray<UEdGraph*> AllGraphs;
	BP->GetAllGraphs(AllGraphs);
	UEdGraph* TargetGraph = nullptr;
	for (UEdGraph* Graph : AllGraphs)
	{
		if (Graph && Graph->GetName().Equals(GraphName, ESearchCase::IgnoreCase))
		{
			TargetGraph = Graph;
			break;
		}
	}
	if (!TargetGraph)
	{
		return MakeErrorJson(FString::Printf(TEXT("Graph '%s' not found in Blueprint '%s'"), *GraphName, *BlueprintName), MCPErrorCodes::NotFound);
	}

	int32 Width = 1600;
	int32 Height = 1200;
	Json->TryGetNumberField(TEXT("width"), Width);
	Json->TryGetNumberField(TEXT("height"), Height);
	Width = FMath::Clamp(Width, 256, 8192);
	Height = FMath::Clamp(Height, 256, 8192);

	FString Filename;
	if (!Json->TryGetStringField(TEXT("filename"), Filename) || Filename.IsEmpty())
	{
		Filename = FString::Printf(TEXT("Graph_%s_%s_%s"), *BlueprintName, *GraphName, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
	}
	if (!Filename.EndsWith(TEXT(".png")))
	{
		Filename += TEXT(".png");
	}

	FString OutputDir = FPaths::ProjectSavedDir() / TEXT("Screenshots");
	FString FullPath = OutputDir / Filename;

	TArray<FColor> Bitmap;
	bool bRenderSuccess = false;
	int32 SEHCode = TryRenderGraphToBitmapSEH(TargetGraph, Width, Height, &Bitmap, &bRenderSuccess);
	if (SEHCode != 0)
	{
		return MakeErrorJson(TEXT("screenshot_graph crashed while rendering the graph (SEH exception caught)."), MCPErrorCodes::OperationFailed);
	}
	if (!bRenderSuccess)
	{
		return MakeErrorJson(TEXT("Failed to render the graph to an image."), MCPErrorCodes::OperationFailed);
	}

	TArray64<uint8> PngData;
	FImageUtils::PNGCompressImageArray(Width, Height, Bitmap, PngData);
	if (PngData.Num() == 0)
	{
		return MakeErrorJson(TEXT("Failed to compress the graph image to PNG."), MCPErrorCodes::OperationFailed);
	}

	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	PlatformFile.CreateDirectoryTree(*OutputDir);

	bool bSaved = FFileHelper::SaveArrayToFile(PngData, *FullPath);
	if (!bSaved)
	{
		return MakeErrorJson(FString::Printf(TEXT("Failed to save graph screenshot to '%s'."), *FullPath));
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("blueprint"), BlueprintName);
	Result->SetStringField(TEXT("graph"), GraphName);
	Result->SetStringField(TEXT("filename"), Filename);
	Result->SetStringField(TEXT("fullPath"), FullPath);
	Result->SetNumberField(TEXT("width"), Width);
	Result->SetNumberField(TEXT("height"), Height);

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: Graph screenshot saved to '%s' (%dx%d)"), *FullPath, Width, Height);

	return JsonToString(Result);
}

// ============================================================
// Vision: inline-image capture + change digest
// ============================================================
// CLAUDE-NOTE: viewport_capture returns PNG bytes as base64 INSIDE the tool result rather than
// writing a file and handing back a path. The round trip (capture -> write -> separate read-file
// tool call -> look) costs two extra agent turns per glance, which in practice means the agent
// stops looking at all and works blind off state queries. Both capture backends here were already
// synchronous and already had the compressed bytes in memory one line before writing them to disk
// (see HandleTakeScreenshot / HandleScreenshotGraph), so this is a strictly smaller code path, not
// a new one. take_high_res_screenshot is deliberately NOT part of this: it is the only genuinely
// deferred capture (TakeHighResScreenShot lands on disk a frame or more later) and ReadPixels
// supersedes it for every purpose vision mode has.

namespace
{
	constexpr int32 MinCaptureSize = 64;
	constexpr int32 MaxCaptureSize = 2048;

	/** Digest is an NxN grid of downsampled luma values. */
	constexpr int32 DigestCells = 8;
	/** No single cell may move more than this (0-255) for two frames to count as the same. */
	constexpr int32 DigestMaxCellDelta = 6;
	/** ...and the average movement across all cells must stay under this. */
	constexpr int32 DigestMeanDelta = 2;

	/**
	 * Downscale (never upscale) to fit MaxSize on the longest edge, force opaque, PNG-compress,
	 * base64-encode, and fingerprint the resulting pixels.
	 *
	 * CLAUDE-NOTE: order matters. Resizing BEFORE PNG compression is the difference between
	 * compressing 1920x1080 and compressing 384x216 — roughly 80ms vs 2ms of game-thread stall.
	 * This runs synchronously inside ProcessOneRequest, so every millisecond here is a millisecond
	 * the editor is frozen.
	 */
	bool EncodeFrame(
		TArray<FColor>& Bitmap, int32 SrcWidth, int32 SrcHeight, int32 MaxSize,
		FString& OutBase64, FString& OutDigest, int32& OutWidth, int32& OutHeight, int64& OutBytes)
	{
		if (SrcWidth <= 0 || SrcHeight <= 0 || Bitmap.Num() < SrcWidth * SrcHeight)
		{
			return false;
		}

		// CLAUDE-NOTE: viewport backbuffer readback frequently comes back with alpha 0, which
		// encodes to a fully transparent PNG — invisible when rendered inline, so the failure looks
		// like "capture succeeded but the image is blank". UE's own screenshot path forces opacity
		// for the same reason. Do it before any resize so the filter cannot blend it back.
		for (FColor& Pixel : Bitmap)
		{
			Pixel.A = 255;
		}

		const int32 LongestEdge = FMath::Max(SrcWidth, SrcHeight);
		TArray<FColor> Resized;
		const FColor* FinalPixels = Bitmap.GetData();
		OutWidth = SrcWidth;
		OutHeight = SrcHeight;

		if (LongestEdge > MaxSize)
		{
			const float Scale = (float)MaxSize / (float)LongestEdge;
			OutWidth = FMath::Max(1, FMath::RoundToInt(SrcWidth * Scale));
			OutHeight = FMath::Max(1, FMath::RoundToInt(SrcHeight * Scale));
			Resized.SetNumUninitialized(OutWidth * OutHeight);
			FImageUtils::ImageResize(
				SrcWidth, SrcHeight, Bitmap,
				OutWidth, OutHeight, Resized,
				/*bResizeSRGBinLinearSpace=*/false, /*bForceOpaqueOutput=*/true);
			FinalPixels = Resized.GetData();
		}

		const int32 PixelCount = OutWidth * OutHeight;
		const TArrayView64<const FColor> View(FinalPixels, PixelCount);

		// CLAUDE-NOTE: this started as an exact CRC of the pixels, which was wrong and only surfaced
		// when run against a real editor. Two consecutive captures of a completely unchanged scene
		// do NOT produce identical pixels: TAA/TSR jitters the sample pattern every frame, and with
		// Lumen or path tracing the viewport is still accumulating temporal samples. An exact hash
		// essentially never matched, so duplicate-frame suppression never fired once.
		//
		// The second attempt was a 64-bit average hash (8x8 cells thresholded against the mean).
		// That was also wrong, and in the more dangerous direction: measured live, spawning a whole
		// sky moved only 2 of 64 bits, because a mid-grey plume appearing over a dark scene barely
		// crosses the mean in any cell. Any tolerance loose enough to absorb render noise would
		// therefore have suppressed real changes.
		//
		// So: keep the downsampled luma itself rather than thresholding it. Comparison is then in
		// actual brightness units, which is a quantity worth reasoning about — an 8x8 box average
		// over a 512px frame averages thousands of pixels per cell, so render noise moves a cell by
		// a level or two, while anything visible moves it by tens.
		TArray<FColor> Tiny;
		Tiny.SetNumUninitialized(DigestCells * DigestCells);
		FImageUtils::ImageResize(OutWidth, OutHeight, TArrayView<const FColor>(FinalPixels, PixelCount),
			DigestCells, DigestCells, Tiny, /*bResizeSRGBinLinearSpace=*/false, /*bForceOpaqueOutput=*/true);

		FString LumaHex;
		LumaHex.Reserve(DigestCells * DigestCells * 2);
		for (int32 i = 0; i < DigestCells * DigestCells; ++i)
		{
			// Rec.601 luma, integer weights summing to 256.
			const uint8 Luma = (uint8)((Tiny[i].R * 77 + Tiny[i].G * 150 + Tiny[i].B * 29) >> 8);
			LumaHex += FString::Printf(TEXT("%02x"), Luma);
		}
		OutDigest = FString::Printf(TEXT("%dx%d-v%s"), OutWidth, OutHeight, *LumaHex);

		TArray64<uint8> PngData;
		FImageUtils::PNGCompressImageArray(OutWidth, OutHeight, View, PngData);
		if (PngData.Num() == 0)
		{
			return false;
		}

		OutBytes = PngData.Num();

		// FBase64::Encode takes a uint32 length. A 2048px frame is ~2 MB at worst so this cannot
		// realistically trip, but a silent truncation here is exactly the class of bug that stays
		// invisible until it isn't.
		if (PngData.Num() > (int64)MAX_uint32)
		{
			return false;
		}

		OutBase64 = FBase64::Encode(PngData.GetData(), (uint32)PngData.Num());
		return !OutBase64.IsEmpty();
	}

	/**
	 * True when two digests describe visually the same frame.
	 *
	 * Requires identical dimensions first, so a resolution change is never mistaken for "no
	 * change". Then compares the per-cell luma with both a per-cell ceiling (catches a small
	 * bright thing appearing in one corner) and a mean (catches a broad, subtle shift such as an
	 * exposure change) — either one alone misses half the cases.
	 */
	bool DigestsMatch(const FString& A, const FString& B)
	{
		if (A.IsEmpty() || B.IsEmpty())
		{
			return false;
		}
		if (A == B)
		{
			return true;
		}

		FString DimsA, HexA, DimsB, HexB;
		if (!A.Split(TEXT("-v"), &DimsA, &HexA) || !B.Split(TEXT("-v"), &DimsB, &HexB))
		{
			return false;
		}

		constexpr int32 ExpectedLen = DigestCells * DigestCells * 2;
		if (DimsA != DimsB || HexA.Len() != ExpectedLen || HexB.Len() != ExpectedLen)
		{
			return false;
		}

		auto HexPair = [](const FString& S, int32 Index) -> int32
		{
			return FParse::HexDigit(S[Index * 2]) * 16 + FParse::HexDigit(S[Index * 2 + 1]);
		};

		int32 MaxDelta = 0;
		int32 SumDelta = 0;
		for (int32 i = 0; i < DigestCells * DigestCells; ++i)
		{
			const int32 Delta = FMath::Abs(HexPair(HexA, i) - HexPair(HexB, i));
			MaxDelta = FMath::Max(MaxDelta, Delta);
			SumDelta += Delta;
		}

		const int32 MeanDelta = SumDelta / (DigestCells * DigestCells);
		return MaxDelta <= DigestMaxCellDelta && MeanDelta <= DigestMeanDelta;
	}
}

FString FBlueprintMCPServer::HandleViewportCapture(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."), MCPErrorCodes::InvalidInput);
	}

	const double StartTime = FPlatformTime::Seconds();

	FString Target = TEXT("level");
	Json->TryGetStringField(TEXT("target"), Target);
	Target = Target.ToLower();

	int32 MaxSize = 512;
	Json->TryGetNumberField(TEXT("maxSize"), MaxSize);
	MaxSize = FMath::Clamp(MaxSize, MinCaptureSize, MaxCaptureSize);

	FString SinceDigest;
	Json->TryGetStringField(TEXT("sinceDigest"), SinceDigest);

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: viewport_capture(target='%s', maxSize=%d)"), *Target, MaxSize);

	// CLAUDE-NOTE: the commandlet is spawned with -nullrhi (see Tools/src/ue-bridge.ts), meaning no
	// render device at all: no viewport, no render target, no Slate renderer. This is the direct
	// analogue of Blender's background mode. Name the reason and the fix — a bare "no viewport
	// found" sends people hunting for a viewport that structurally cannot exist in that process.
	// CLAUDE-NOTE: capture requires the actual editor, and headless rendering was MEASURED and
	// rejected on 2026-07-27 rather than assumed. For the record, so nobody re-litigates it:
	//
	// `-renderoffscreen` alone changes nothing — FApp::CanEverRender() is
	// `(!IsRunningCommandlet() || IsAllowCommandletRendering()) && ... && !bHasNullRHIOnCommandline`,
	// so a commandlet also needs the `-AllowCommandletRendering` switch (which sets
	// PRIVATE_GAllowCommandletRendering) and must drop `-nullrhi`.
	//
	// With all three set correctly the RHI does come up, and it is still not worth it:
	//   startup  8.3s -> 98.9s   (12x)
	//   memory   1814 MB -> 3265 MB   (+80%)
	//   graph capture -> SEH crash (FWidgetRenderer needs a Slate application a commandlet lacks;
	//                    the SEH wrapper caught it, which is exactly why that wrapper exists)
	//   level/PIE capture -> impossible regardless; a commandlet has no level viewport client
	//
	// So the editor requirement stays. Gate on bIsEditor first and name that as the reason, rather
	// than blaming -nullrhi, which is only one of several things that would have to change.
	if (!bIsEditor || !FApp::CanEverRender())
	{
		return MakeErrorJson(
			TEXT("Capture requires the UE5 editor. This process is a headless commandlet, which has ")
			TEXT("no level viewport and no Slate application to render a graph through. Open the ")
			TEXT("project in the editor — the editor subsystem takes over port 9847 automatically — ")
			TEXT("and retry. (Headless rendering was measured and rejected: it costs 12x startup and ")
			TEXT("+80% memory, and graph capture crashes without a Slate app.)"),
			MCPErrorCodes::OperationFailed);
	}

	if (!GEditor)
	{
		return MakeErrorJson(TEXT("Editor not available."), MCPErrorCodes::OperationFailed);
	}

	TArray<FColor> Bitmap;
	int32 SrcWidth = 0;
	int32 SrcHeight = 0;
	FString Method;

	if (Target == TEXT("graph"))
	{
		FString BlueprintName;
		FString GraphName;
		Json->TryGetStringField(TEXT("blueprint"), BlueprintName);
		Json->TryGetStringField(TEXT("graph"), GraphName);
		if (BlueprintName.IsEmpty() || GraphName.IsEmpty())
		{
			return MakeErrorJson(
				TEXT("target='graph' requires both 'blueprint' and 'graph'."),
				MCPErrorCodes::InvalidInput);
		}

		FString LoadError;
		UBlueprint* BP = LoadBlueprintByName(BlueprintName, LoadError);
		if (!BP)
		{
			return MakeErrorJson(LoadError, MCPErrorCodes::NotFound);
		}

		TArray<UEdGraph*> AllGraphs;
		BP->GetAllGraphs(AllGraphs);
		UEdGraph* TargetGraph = nullptr;
		for (UEdGraph* Graph : AllGraphs)
		{
			if (Graph && Graph->GetName().Equals(GraphName, ESearchCase::IgnoreCase))
			{
				TargetGraph = Graph;
				break;
			}
		}
		if (!TargetGraph)
		{
			return MakeErrorJson(
				FString::Printf(TEXT("Graph '%s' not found in Blueprint '%s'"), *GraphName, *BlueprintName),
				MCPErrorCodes::NotFound);
		}

		// CLAUDE-NOTE: render the graph directly at the requested size instead of rendering large
		// and downscaling. Node text stops being legible below ~1024px wide, so a graph frame is
		// inherently more expensive than a level frame (~1000 tokens vs ~150) — rendering at target
		// size at least avoids paying for pixels that get thrown away. 4:3 matches the existing
		// screenshot_graph default aspect.
		SrcWidth = MaxSize;
		SrcHeight = FMath::Max(MinCaptureSize, (MaxSize * 3) / 4);
		Json->TryGetNumberField(TEXT("width"), SrcWidth);
		Json->TryGetNumberField(TEXT("height"), SrcHeight);
		SrcWidth = FMath::Clamp(SrcWidth, MinCaptureSize, MaxCaptureSize);
		SrcHeight = FMath::Clamp(SrcHeight, MinCaptureSize, MaxCaptureSize);

		bool bRenderSuccess = false;
		const int32 SEHCode = TryRenderGraphToBitmapSEH(TargetGraph, SrcWidth, SrcHeight, &Bitmap, &bRenderSuccess);
		if (SEHCode != 0)
		{
			return MakeErrorJson(
				TEXT("viewport_capture crashed while rendering the graph (SEH exception caught)."),
				MCPErrorCodes::OperationFailed);
		}
		if (!bRenderSuccess)
		{
			return MakeErrorJson(TEXT("Failed to render the graph to an image."), MCPErrorCodes::OperationFailed);
		}
		Method = TEXT("SGraphEditor/FWidgetRenderer");
	}
	else if (Target == TEXT("level") || Target == TEXT("pie"))
	{
		FViewport* Viewport = nullptr;

		if (Target == TEXT("pie"))
		{
			if (!GEditor->PlayWorld || !GEngine || !GEngine->GameViewport || !GEngine->GameViewport->Viewport)
			{
				return MakeErrorJson(
					TEXT("target='pie' requires a running PIE session. Start one with start_pie, or ")
					TEXT("use target='level' to capture the editor viewport instead."),
					MCPErrorCodes::OperationFailed);
			}
			Viewport = GEngine->GameViewport->Viewport;
			Method = TEXT("FViewport::ReadPixels (PIE)");
		}
		else
		{
			FLevelEditorViewportClient* ViewportClient = nullptr;
			FString Diagnostic;
			Viewport = ResolveCaptureViewport(ViewportClient, Diagnostic);
			if (!Viewport)
			{
				return MakeErrorJson(
					FString::Printf(
						TEXT("No level editor viewport with a usable size (%s). Open a Level Editor ")
						TEXT("viewport tab and make sure it is visible, or use target='graph' to ")
						TEXT("capture a Blueprint graph, which needs no viewport."), *Diagnostic),
					MCPErrorCodes::OperationFailed);
			}

			// CLAUDE-NOTE: the editor viewport only redraws when something invalidates it. With
			// realtime rendering off (the default for an idle editor) ReadPixels hands back
			// whatever was last drawn — so a capture taken right after spawn_actor can show the
			// pre-spawn frame, and the agent concludes its edit silently failed. Force a redraw
			// first. This is the most confusing failure mode in the feature and it is invisible in
			// a realtime-enabled editor, which is exactly how it survives testing.
			if (ViewportClient)
			{
				ViewportClient->Invalidate();
			}
			Viewport->Draw();

			Method = TEXT("FViewport::ReadPixels (level)");
		}

		SrcWidth = Viewport->GetSizeXY().X;
		SrcHeight = Viewport->GetSizeXY().Y;
		if (SrcWidth <= 0 || SrcHeight <= 0)
		{
			return MakeErrorJson(TEXT("Viewport has invalid dimensions."), MCPErrorCodes::OperationFailed);
		}

		if (!Viewport->ReadPixels(Bitmap) || Bitmap.Num() == 0)
		{
			return MakeErrorJson(TEXT("Failed to read pixels from viewport."), MCPErrorCodes::OperationFailed);
		}
	}
	else
	{
		return MakeErrorJson(
			FString::Printf(TEXT("Unknown target '%s'. Expected 'level', 'pie', or 'graph'."), *Target),
			MCPErrorCodes::InvalidInput);
	}

	FString ImageBase64;
	FString Digest;
	int32 OutWidth = 0;
	int32 OutHeight = 0;
	int64 PngBytes = 0;
	if (!EncodeFrame(Bitmap, SrcWidth, SrcHeight, MaxSize, ImageBase64, Digest, OutWidth, OutHeight, PngBytes))
	{
		return MakeErrorJson(TEXT("Failed to encode the captured frame to PNG."), MCPErrorCodes::OperationFailed);
	}

	const double ElapsedMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("target"), Target);
	Result->SetStringField(TEXT("method"), Method);
	Result->SetStringField(TEXT("digest"), Digest);
	Result->SetNumberField(TEXT("width"), OutWidth);
	Result->SetNumberField(TEXT("height"), OutHeight);
	Result->SetNumberField(TEXT("nativeWidth"), SrcWidth);
	Result->SetNumberField(TEXT("nativeHeight"), SrcHeight);
	Result->SetNumberField(TEXT("elapsedMs"), FMath::RoundToInt(ElapsedMs));

	// Visually the same as what the caller already has: skip the payload, keep the metadata. Saves
	// the tokens, not the game-thread stall — the frame had to be rendered to know this.
	if (DigestsMatch(SinceDigest, Digest))
	{
		Result->SetBoolField(TEXT("unchanged"), true);
		Result->SetNumberField(TEXT("bytes"), 0);
		UE_LOG(LogTemp, Verbose, TEXT("BlueprintMCP: viewport_capture unchanged (digest %s), payload suppressed."), *Digest);
		return JsonToString(Result);
	}

	Result->SetBoolField(TEXT("unchanged"), false);
	Result->SetNumberField(TEXT("bytes"), (double)PngBytes);
	Result->SetStringField(TEXT("mimeType"), TEXT("image/png"));
	Result->SetStringField(TEXT("imageBase64"), ImageBase64);

	bool bSaveToDisk = false;
	Json->TryGetBoolField(TEXT("saveToDisk"), bSaveToDisk);
	if (bSaveToDisk)
	{
		FString Filename;
		if (!Json->TryGetStringField(TEXT("filename"), Filename) || Filename.IsEmpty())
		{
			Filename = FString::Printf(TEXT("Capture_%s_%s"), *Target, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
		}
		if (!Filename.EndsWith(TEXT(".png")))
		{
			Filename += TEXT(".png");
		}

		const FString OutputDir = FPaths::ProjectSavedDir() / TEXT("Screenshots");
		const FString FullPath = OutputDir / Filename;

		TArray<uint8> DecodedPng;
		if (FBase64::Decode(ImageBase64, DecodedPng))
		{
			FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*OutputDir);
			if (FFileHelper::SaveArrayToFile(DecodedPng, *FullPath))
			{
				Result->SetStringField(TEXT("filename"), Filename);
				Result->SetStringField(TEXT("fullPath"), FullPath);
			}
		}
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: viewport_capture target='%s' %dx%d (%lld B PNG) in %.0f ms"),
		*Target, OutWidth, OutHeight, PngBytes, ElapsedMs);

	return JsonToString(Result);
}

// ============================================================
// HandleSceneDigest — cheap "did anything change" fingerprint
// ============================================================
// CLAUDE-NOTE: deliberately coarse, and deliberately NOT a transform hash. Hashing every actor's
// transform is O(actors) per call and gets genuinely expensive on a large level — which defeats
// the point, since the digest exists to cost less than the capture it avoids. Level counts come
// from ULevel::Actors.Num() (O(levels), not O(actors)); the exact "did the picture change"
// question is answered instead by the pixel CRC in viewport_capture's response, which is precise
// and costs nothing extra because the frame was rendered anyway.

FString FBlueprintMCPServer::HandleSceneDigest(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body."), MCPErrorCodes::InvalidInput);
	}

	FString Scope = TEXT("level");
	Json->TryGetStringField(TEXT("scope"), Scope);
	Scope = Scope.ToLower();

	if (!bIsEditor || !GEditor)
	{
		return MakeErrorJson(TEXT("scene_digest requires editor mode."), MCPErrorCodes::OperationFailed);
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("scope"), Scope);

	if (Scope == TEXT("graph"))
	{
		FString BlueprintName;
		FString GraphName;
		Json->TryGetStringField(TEXT("blueprint"), BlueprintName);
		Json->TryGetStringField(TEXT("graph"), GraphName);
		if (BlueprintName.IsEmpty() || GraphName.IsEmpty())
		{
			return MakeErrorJson(
				TEXT("scope='graph' requires both 'blueprint' and 'graph'."),
				MCPErrorCodes::InvalidInput);
		}

		FString LoadError;
		UBlueprint* BP = LoadBlueprintByName(BlueprintName, LoadError);
		if (!BP)
		{
			return MakeErrorJson(LoadError, MCPErrorCodes::NotFound);
		}

		TArray<UEdGraph*> AllGraphs;
		BP->GetAllGraphs(AllGraphs);
		UEdGraph* TargetGraph = nullptr;
		for (UEdGraph* Graph : AllGraphs)
		{
			if (Graph && Graph->GetName().Equals(GraphName, ESearchCase::IgnoreCase))
			{
				TargetGraph = Graph;
				break;
			}
		}
		if (!TargetGraph)
		{
			return MakeErrorJson(
				FString::Printf(TEXT("Graph '%s' not found in Blueprint '%s'"), *GraphName, *BlueprintName),
				MCPErrorCodes::NotFound);
		}

		// Graphs are tens of nodes, not thousands of actors — a full structural hash is genuinely
		// cheap here, unlike the level case.
		FString Material;
		int32 LinkCount = 0;
		for (UEdGraphNode* Node : TargetGraph->Nodes)
		{
			if (!Node) continue;
			Material += Node->NodeGuid.ToString();
			Material += FString::Printf(TEXT(":%d,%d;"), Node->NodePosX, Node->NodePosY);
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!Pin) continue;
				for (UEdGraphPin* Linked : Pin->LinkedTo)
				{
					if (!Linked || !Linked->GetOwningNodeUnchecked()) continue;
					Material += Pin->PinName.ToString();
					Material += TEXT(">");
					Material += Linked->GetOwningNodeUnchecked()->NodeGuid.ToString();
					Material += TEXT("|");
					++LinkCount;
				}
			}
		}

		const uint32 GraphCrc = FCrc::StrCrc32(*Material);
		Result->SetStringField(TEXT("digest"),
			FString::Printf(TEXT("g-%d-%d-%08x"), TargetGraph->Nodes.Num(), LinkCount, GraphCrc));
		Result->SetStringField(TEXT("blueprint"), BlueprintName);
		Result->SetStringField(TEXT("graph"), GraphName);
		Result->SetNumberField(TEXT("nodeCount"), TargetGraph->Nodes.Num());
		Result->SetNumberField(TEXT("linkCount"), LinkCount);
		return JsonToString(Result);
	}

	if (Scope != TEXT("level"))
	{
		return MakeErrorJson(
			FString::Printf(TEXT("Unknown scope '%s'. Expected 'level' or 'graph'."), *Scope),
			MCPErrorCodes::InvalidInput);
	}

	UWorld* World = GEditor->GetEditorWorldContext().World();
	if (!World)
	{
		return MakeErrorJson(TEXT("No editor world available."), MCPErrorCodes::OperationFailed);
	}

	const FString LevelName = World->GetMapName();

	int32 ActorCount = 0;
	for (ULevel* Level : World->GetLevels())
	{
		if (Level)
		{
			ActorCount += Level->Actors.Num();
		}
	}

	TArray<FString> SelectedNames;
	if (USelection* Selection = GEditor->GetSelectedActors())
	{
		for (FSelectionIterator It(*Selection); It; ++It)
		{
			if (AActor* Actor = Cast<AActor>(*It))
			{
				SelectedNames.Add(Actor->GetActorNameOrLabel());
			}
		}
	}
	SelectedNames.Sort();

	TArray<UPackage*> DirtyPackages;
	FEditorFileUtils::GetDirtyPackages(DirtyPackages);
	TArray<FString> DirtyNames;
	for (UPackage* Package : DirtyPackages)
	{
		if (Package)
		{
			DirtyNames.Add(Package->GetName());
		}
	}
	DirtyNames.Sort();

	const bool bPieRunning = GEditor->PlayWorld != nullptr;

	const FString Material = FString::Printf(
		TEXT("%s|%d|%s|%s|%d"),
		*LevelName, ActorCount,
		*FString::Join(SelectedNames, TEXT(",")),
		*FString::Join(DirtyNames, TEXT(",")),
		bPieRunning ? 1 : 0);

	const uint32 LevelCrc = FCrc::StrCrc32(*Material);

	Result->SetStringField(TEXT("digest"), FString::Printf(TEXT("l-%d-%08x"), ActorCount, LevelCrc));
	Result->SetStringField(TEXT("level"), LevelName);
	Result->SetNumberField(TEXT("actorCount"), ActorCount);
	Result->SetNumberField(TEXT("selectedCount"), SelectedNames.Num());
	Result->SetNumberField(TEXT("dirtyPackageCount"), DirtyNames.Num());
	Result->SetBoolField(TEXT("pieRunning"), bPieRunning);

	return JsonToString(Result);
}

// ============================================================
// HandleCaptureView — render from an arbitrary or placed camera
// ============================================================

// CLAUDE-NOTE: this tool exists because an agent driving the editor could not SEE what it was
// doing. take_screenshot/viewport_capture photograph the EDITOR viewport, and PIE (as started by
// start_pie) opens as a separate floating window the built-ins cannot reach, so every visual defect
// in the Riot Crowd milestone was found by a human flying a camera around. The user then asked for
// exactly this: "set up cameras facing each group... you should be able to see what's going on."
//
// A transient SceneCapture2D renders one frame from EITHER an ad-hoc transform OR an existing
// CameraActor the user placed, into a PNG the agent reads back. Works on the PIE world when one is
// running (crowds, gameplay), otherwise the editor world (level inspection) — overridable via
// "world". Promoted to CORE from the riot plugin by explicit owner decision: seeing is not a
// crowd-specific need.
FString FBlueprintMCPServer::HandleCaptureView(const FString& Body)
{
	TSharedPtr<FJsonObject> Parsed = ParseBodyJson(Body);
	if (!Parsed.IsValid())
	{
		return MakeErrorJson(TEXT("Request body must be valid JSON."));
	}

	// ----- world selection -----
	FString WorldChoice = TEXT("auto");
	Parsed->TryGetStringField(TEXT("world"), WorldChoice);

	UWorld* World = nullptr;
	FString WorldUsed;
	const bool bPieAvailable = GEditor && GEditor->PlayWorld;
	if (WorldChoice.Equals(TEXT("pie"), ESearchCase::IgnoreCase))
	{
		if (!bPieAvailable)
		{
			return MakeErrorJson(TEXT("world:'pie' was requested but PIE is not running. Use start_pie first, or world:'editor'."));
		}
		World = GEditor->PlayWorld;
		WorldUsed = TEXT("pie");
	}
	else if (WorldChoice.Equals(TEXT("editor"), ESearchCase::IgnoreCase))
	{
		World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		WorldUsed = TEXT("editor");
	}
	else
	{
		World = bPieAvailable ? GEditor->PlayWorld.Get()
			: (GEditor ? GEditor->GetEditorWorldContext().World() : nullptr);
		WorldUsed = bPieAvailable ? TEXT("pie") : TEXT("editor");
	}
	if (!World)
	{
		return MakeErrorJson(TEXT("No world is available to capture."));
	}

	// ----- camera source: an existing CameraActor by label, or an ad-hoc transform -----
	FVector Location = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	double Fov = 90.0;
	FString CameraActorLabel;
	bool bHaveCamera = false;

	if (Parsed->TryGetStringField(TEXT("cameraActor"), CameraActorLabel) && !CameraActorLabel.IsEmpty())
	{
		for (TActorIterator<ACameraActor> It(World); It; ++It)
		{
			ACameraActor* Camera = *It;
			if (Camera->GetActorLabel().Equals(CameraActorLabel, ESearchCase::IgnoreCase)
				|| Camera->GetName().Equals(CameraActorLabel, ESearchCase::IgnoreCase))
			{
				Location = Camera->GetActorLocation();
				Rotation = Camera->GetActorRotation();
				if (const UCameraComponent* CameraComponent = Camera->GetCameraComponent())
				{
					Fov = CameraComponent->FieldOfView;
				}
				bHaveCamera = true;
				break;
			}
		}
		if (!bHaveCamera)
		{
			return MakeErrorJson(FString::Printf(
				TEXT("No CameraActor labelled '%s' in the %s world. Place one, or pass location/lookAt instead."),
				*CameraActorLabel, *WorldUsed));
		}
	}
	else
	{
		const TSharedPtr<FJsonObject>* LocationObject = nullptr;
		if (!Parsed->TryGetObjectField(TEXT("location"), LocationObject))
		{
			return MakeErrorJson(TEXT("Either cameraActor or location {x,y,z} is required."));
		}
		double X = 0, Y = 0, Z = 0;
		(*LocationObject)->TryGetNumberField(TEXT("x"), X);
		(*LocationObject)->TryGetNumberField(TEXT("y"), Y);
		(*LocationObject)->TryGetNumberField(TEXT("z"), Z);
		Location = FVector(X, Y, Z);

		const TSharedPtr<FJsonObject>* LookAtObject = nullptr;
		const TSharedPtr<FJsonObject>* RotationObject = nullptr;
		if (Parsed->TryGetObjectField(TEXT("lookAt"), LookAtObject))
		{
			double LX = 0, LY = 0, LZ = 0;
			(*LookAtObject)->TryGetNumberField(TEXT("x"), LX);
			(*LookAtObject)->TryGetNumberField(TEXT("y"), LY);
			(*LookAtObject)->TryGetNumberField(TEXT("z"), LZ);
			Rotation = (FVector(LX, LY, LZ) - Location).Rotation();
		}
		else if (Parsed->TryGetObjectField(TEXT("rotation"), RotationObject))
		{
			double Pitch = 0, Yaw = 0, Roll = 0;
			(*RotationObject)->TryGetNumberField(TEXT("pitch"), Pitch);
			(*RotationObject)->TryGetNumberField(TEXT("yaw"), Yaw);
			(*RotationObject)->TryGetNumberField(TEXT("roll"), Roll);
			Rotation = FRotator(Pitch, Yaw, Roll);
		}
		Parsed->TryGetNumberField(TEXT("fov"), Fov);
	}

	double WidthIn = 1280.0, HeightIn = 720.0;
	Parsed->TryGetNumberField(TEXT("width"), WidthIn);
	Parsed->TryGetNumberField(TEXT("height"), HeightIn);
	const int32 Width = FMath::Clamp(static_cast<int32>(WidthIn), 64, 3840);
	const int32 Height = FMath::Clamp(static_cast<int32>(HeightIn), 64, 2160);

	FString Name = TEXT("capture_view");
	Parsed->TryGetStringField(TEXT("name"), Name);
	Name = FPaths::MakeValidFileName(Name);

	FActorSpawnParameters SpawnParams;
	SpawnParams.ObjectFlags |= RF_Transient;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ASceneCapture2D* CaptureActor = World->SpawnActor<ASceneCapture2D>(Location, Rotation, SpawnParams);
	if (!CaptureActor)
	{
		return MakeErrorJson(TEXT("Failed to spawn the capture camera."));
	}

	USceneCaptureComponent2D* Capture = CaptureActor->GetCaptureComponent2D();
	UTextureRenderTarget2D* RenderTarget = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
	RenderTarget->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA8;
	RenderTarget->InitAutoFormat(Width, Height);
	RenderTarget->UpdateResourceImmediate(true);

	Capture->TextureTarget = RenderTarget;
	Capture->FOVAngle = static_cast<float>(Fov);
	// FinalColorLDR = the post-processed image a player would see, not raw scene colour.
	Capture->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
	Capture->bCaptureEveryFrame = false;
	Capture->bAlwaysPersistRenderingState = true;
	Capture->CaptureScene();
	FlushRenderingCommands();

	TArray<FColor> Pixels;
	FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
	const bool bRead = Resource && Resource->ReadPixels(Pixels);
	CaptureActor->Destroy();

	if (!bRead || Pixels.Num() != Width * Height)
	{
		return MakeErrorJson(TEXT("Render target readback failed."));
	}
	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}

	TArray64<uint8> PngBytes;
	FImageUtils::PNGCompressImageArray(Width, Height, Pixels, PngBytes);

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Captures");
	IFileManager::Get().MakeDirectory(*Directory, /*Tree=*/true);
	const FString FilePath = Directory / (Name + TEXT(".png"));
	if (!FFileHelper::SaveArrayToFile(PngBytes, *FilePath))
	{
		return MakeErrorJson(FString::Printf(TEXT("Could not write '%s'."), *FilePath));
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("path"), FPaths::ConvertRelativePathToFull(FilePath));
	Result->SetStringField(TEXT("world"), WorldUsed);
	if (bHaveCamera)
	{
		Result->SetStringField(TEXT("cameraActor"), CameraActorLabel);
	}
	Result->SetNumberField(TEXT("width"), Width);
	Result->SetNumberField(TEXT("height"), Height);
	Result->SetNumberField(TEXT("fov"), Fov);
	Result->SetNumberField(TEXT("bytes"), static_cast<double>(PngBytes.Num()));
	return JsonToString(Result);
}

// ============================================================
// HandleWidgetPreview — a Widget Blueprint as a picture, plus where every widget ended up
// ============================================================
// CLAUDE-NOTE (2026-12-10): the widget is created the way the UMG designer does it (design-time flags), so PreConstruct
// runs but Construct, Tick and other game logic do not. It is drawn off-screen; no Widget Blueprint editor is needed.
// The measured rectangles come from the same draw, so they are what the picture shows.

namespace
{
	struct FWidgetPreviewRequest
	{
		UWidgetBlueprint* BP = nullptr;
		UWorld* World = nullptr;
		FString Animation;
		double Time = 0;
		int32 Width = 1920;
		int32 Height = 1080;
		float Scale = 1.f;
		FLinearColor Background = FLinearColor(0.05f, 0.05f, 0.05f);
	};

	// CLAUDE-NOTE (2026-12-10): with design-time flags UWidget::SynchronizeProperties shows and enables every widget, so a
	// collapsed image covered the text under it and was reported as visible. Put back what the widget itself says. It has to
	// read the properties: the getters return the Slate state that was just overridden. ForEachWidgetAndDescendants is no
	// use here, it skips the nested User Widgets themselves.
	void ApplyOwnVisibility(const UWidgetTree* Tree)
	{
		if (!Tree) return;
		Tree->ForEachWidget([](UWidget* Item)
		{
			if (const TSharedPtr<SWidget> Slate = Item->GetCachedWidget())
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				Slate->SetVisibility(UWidget::ConvertSerializedVisibilityToRuntime(Item->Visibility));
				Slate->SetEnabled((bool)Item->bIsEnabled);
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
			if (const UUserWidget* Nested = Cast<UUserWidget>(Item)) ApplyOwnVisibility(Nested->WidgetTree);
		});
	}

	void WidgetPreviewInner(const FWidgetPreviewRequest& Request, TArray<FColor>& OutBitmap, TArray<TSharedPtr<FJsonValue>>& OutWidgets, FString& Error)
	{
		FWidgetBlueprintEditorUtils::FCreateWidgetFromBlueprintParams Params;
		Params.FlagsToApply = EWidgetDesignFlags::Designing;
		UUserWidget* Widget = FWidgetBlueprintEditorUtils::CreateUserWidgetFromBlueprint(Request.World, Request.BP, Params);
		if (!Widget)
		{
			Error = TEXT("The widget could not be created");
			return;
		}
		TStrongObjectPtr<UUserWidget> KeepAlive(Widget);
		{
			TSharedRef<SWidget> Content = Widget->TakeWidget();
			ApplyOwnVisibility(Widget->WidgetTree);
			TSharedRef<SWidget> Scene = SNew(SOverlay)
				+ SOverlay::Slot()[SNew(SColorBlock).Color(Request.Background)]
				+ SOverlay::Slot()[Content];

			const FVector2D Size(Request.Width, Request.Height);
			FWidgetRenderer Renderer(/*bUseGammaCorrection=*/true);
			// CLAUDE-NOTE: the renderer already writes sRGB values, so the target must store them as they are. With "true"
			// here as well every mid tone is encoded twice (grey 63 came out as 136); pure colours hide the mistake.
			TStrongObjectPtr<UTextureRenderTarget2D> Target(FWidgetRenderer::CreateTargetFor(Size, TF_Bilinear, /*bUseGammaCorrection=*/false));
			Renderer.DrawWidget(Target.Get(), Scene, Request.Scale, Size, 0.f);

			if (!Request.Animation.IsEmpty())
			{
				UWidgetAnimation* Animation = nullptr;
				TArray<FString> Names;
				for (UWidgetAnimation* Candidate : CastChecked<UWidgetBlueprintGeneratedClass>(Widget->GetClass())->Animations)
				{
					FString Name = Candidate ? Candidate->GetName() : FString();
					Name.RemoveFromEnd(TEXT("_INST"));
					Names.Add(Name);
					if (Name.Equals(Request.Animation, ESearchCase::IgnoreCase)) Animation = Candidate;
				}
				if (Animation)
				{
					Widget->PlayAnimation(Animation, (float)Request.Time);
					Widget->PauseAnimation(Animation);
					Widget->SetAnimationCurrentTime(Animation, (float)Request.Time);
					Widget->FlushAnimations();
				}
				else Error = FString::Printf(TEXT("There is no animation '%s'. Animations: %s"), *Request.Animation, Names.Num() ? *FString::Join(Names, TEXT(", ")) : TEXT("(none)"));
			}
			if (Error.IsEmpty())
			{
				// The first draw is what asks for textures and fonts; let them arrive, then draw for real.
				IStreamingManager::Get().StreamAllResources(2.f);
				FlushRenderingCommands();
				Renderer.DrawWidget(Target.Get(), Scene, Request.Scale, Size, 0.f);
				Renderer.DrawWidget(Target.Get(), Scene, Request.Scale, Size, 0.f);
				FlushRenderingCommands();
				FRenderTarget* Resource = Target->GameThread_GetRenderTargetResource();
				if (!Resource || !Resource->ReadPixels(OutBitmap) || OutBitmap.Num() != Request.Width * Request.Height) Error = TEXT("The picture could not be read back");
			}
			if (Error.IsEmpty() && Widget->WidgetTree)
			{
				Widget->WidgetTree->ForEachWidget([&](UWidget* Item)
				{
					const TSharedPtr<SWidget> Slate = Item->GetCachedWidget();
					if (!Slate.IsValid()) return;
					const FSlateRect Rect = Item->GetCachedGeometry().GetRenderBoundingRect();
					const FVector2D Local = FVector2D(Item->GetCachedGeometry().GetLocalSize());
					const FVector2D Desired = FVector2D(Slate->GetDesiredSize());
					TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
					Row->SetStringField(TEXT("name"), Item->GetName());
					Row->SetStringField(TEXT("class"), Item->GetClass()->GetName());
					if (Item->GetParent()) Row->SetStringField(TEXT("parent"), Item->GetParent()->GetName());
					Row->SetNumberField(TEXT("x"), Rect.Left);
					Row->SetNumberField(TEXT("y"), Rect.Top);
					Row->SetNumberField(TEXT("w"), Rect.Right - Rect.Left);
					Row->SetNumberField(TEXT("h"), Rect.Bottom - Rect.Top);
					Row->SetNumberField(TEXT("localW"), Local.X);
					Row->SetNumberField(TEXT("localH"), Local.Y);
					Row->SetNumberField(TEXT("desiredW"), Desired.X);
					Row->SetNumberField(TEXT("desiredH"), Desired.Y);
					Row->SetNumberField(TEXT("opacity"), Item->GetRenderOpacity());
					bool bVisible = true;
					for (UWidget* Up = Item; Up; Up = Up->GetParent()) bVisible &= Up->GetVisibility() != ESlateVisibility::Collapsed && Up->GetVisibility() != ESlateVisibility::Hidden;
					Row->SetBoolField(TEXT("visible"), bVisible);
					if (const UTextBlock* Text = Cast<UTextBlock>(Item))
					{
						Row->SetStringField(TEXT("text"), Text->GetText().ToString());
						// CLAUDE-NOTE: the desired width of wrapped text counts the space a line was broken at, which is never seen.
						if (Text->GetAutoWrapText()) Row->SetNumberField(TEXT("wrapSlack"), FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(TEXT(" "), Text->GetFont()).X);
					}
					OutWidgets.Add(MakeShared<FJsonValueObject>(Row));
				});
			}
			Widget->StopAllAnimations();
		}
		FWidgetBlueprintEditorUtils::DestroyUserWidget(Widget);
	}
}

int32 TryWidgetPreviewSEH(const FWidgetPreviewRequest* Request, TArray<FColor>* OutBitmap, TArray<TSharedPtr<FJsonValue>>* OutWidgets, FString* OutError)
{
#if PLATFORM_WINDOWS
	__try
	{
		WidgetPreviewInner(*Request, *OutBitmap, *OutWidgets, *OutError);
		return 0;
	}
	__except (1)
	{
		return -1;
	}
#else
	WidgetPreviewInner(*Request, *OutBitmap, *OutWidgets, *OutError);
	return 0;
#endif
}

FString FBlueprintMCPServer::HandleWidgetPreview(const FString& Body)
{
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body."));
	FString Name, Error;
	Json->TryGetStringField(TEXT("blueprint"), Name);
	if (Name.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: blueprint"), MCPErrorCodes::InvalidInput);
	FWidgetPreviewRequest Request;
	int32 MaxSize = 1024;
	Json->TryGetNumberField(TEXT("width"), Request.Width);
	Json->TryGetNumberField(TEXT("height"), Request.Height);
	Json->TryGetNumberField(TEXT("maxSize"), MaxSize);
	Json->TryGetNumberField(TEXT("time"), Request.Time);
	Json->TryGetStringField(TEXT("animation"), Request.Animation);
	double Scale = 1.0;
	if (Json->TryGetNumberField(TEXT("scale"), Scale)) Request.Scale = (float)Scale;
	const TArray<TSharedPtr<FJsonValue>>* Color = nullptr;
	if (Json->TryGetArrayField(TEXT("background"), Color) && Color->Num() == 3)
	{
		Request.Background = FLinearColor((float)(*Color)[0]->AsNumber(), (float)(*Color)[1]->AsNumber(), (float)(*Color)[2]->AsNumber());
	}
	if (Request.Width < 16 || Request.Height < 16 || Request.Width > 8192 || Request.Height > 8192) return MakeErrorJson(TEXT("width and height must be between 16 and 8192"), MCPErrorCodes::InvalidInput);
	if (Request.Scale <= 0.01f || Request.Scale > 10.f) return MakeErrorJson(TEXT("scale must be between 0.01 and 10"), MCPErrorCodes::InvalidInput);
	Request.BP = LoadWidgetBlueprintByName(Name, Error);
	if (!Request.BP) return MakeErrorJson(Error);
	if (!bIsEditor) return MakeErrorJson(TEXT("widget_preview needs the full editor: the headless server cannot draw."));
	if (!Request.BP->GeneratedClass || Request.BP->Status == BS_Error) return MakeErrorJson(TEXT("This Widget Blueprint does not compile, so it cannot be shown. See validate_blueprint."));
	Request.World = GEditor->GetEditorWorldContext().World();

	TArray<FColor> Bitmap;
	TArray<TSharedPtr<FJsonValue>> Widgets;
	// CLAUDE-NOTE (2026-12-10): Slate encodes with the engine's display gamma, and r.DefaultBackBufferPixelFormat=3 (usual in
	// disguise projects) sets that to 1, which made every preview far too dark. The render thread reads it, hence the flushes.
	// It is restored here and not inside the draw, so that a caught crash restores it too.
	FlushRenderingCommands();
	const float ProjectGamma = GEngine->DisplayGamma;
	GEngine->DisplayGamma = 2.2f;
	const int32 Crashed = TryWidgetPreviewSEH(&Request, &Bitmap, &Widgets, &Error);
	FlushRenderingCommands();
	GEngine->DisplayGamma = ProjectGamma;
	if (Crashed != 0) return MakeErrorJson(TEXT("Drawing the widget crashed (caught)."), MCPErrorCodes::OperationFailed);
	if (!Error.IsEmpty()) return MakeErrorJson(Error);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	FString File;
	if (Json->TryGetStringField(TEXT("file"), File) && !File.IsEmpty())
	{
		for (FColor& Pixel : Bitmap) Pixel.A = 255;
		TArray64<uint8> Png;
		FImageUtils::PNGCompressImageArray(Request.Width, Request.Height, TArrayView64<const FColor>(Bitmap.GetData(), Bitmap.Num()), Png);
		File = FPaths::ConvertRelativePathToFull(File);
		if (!FFileHelper::SaveArrayToFile(Png, *File)) return MakeErrorJson(FString::Printf(TEXT("Could not write %s"), *File));
		Result->SetStringField(TEXT("file"), File);
	}
	FString Base64, Digest;
	int32 OutWidth = 0, OutHeight = 0;
	int64 Bytes = 0;
	if (!EncodeFrame(Bitmap, Request.Width, Request.Height, FMath::Clamp(MaxSize, 64, 2048), Base64, Digest, OutWidth, OutHeight, Bytes)) return MakeErrorJson(TEXT("Failed to encode the picture."), MCPErrorCodes::OperationFailed);
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("blueprint"), Request.BP->GetPathName());
	Result->SetStringField(TEXT("image"), Base64);
	Result->SetNumberField(TEXT("width"), Request.Width);
	Result->SetNumberField(TEXT("height"), Request.Height);
	Result->SetArrayField(TEXT("widgets"), Widgets);
	return JsonToString(Result);
}
