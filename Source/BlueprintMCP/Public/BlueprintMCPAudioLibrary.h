#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "BlueprintMCPAudioLibrary.generated.h"

class UMetaSoundSource;
class UMetaSoundSourceBuilder;
class USoundSubmixBase;
class USoundSubmixWithParentBase;

/** Audio steps that Unreal does not offer to Python. Called by Tools/python/ue_audio.py. */
UCLASS()
class BLUEPRINTMCP_API UBlueprintMCPAudioLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Replace the graph of an existing MetaSound asset with the builder's. Returns an error, empty when it worked.
	 *
	 * CLAUDE-NOTE (2026-12-10): the scriptable BuildAndOverwriteMetaSound refuses every saved asset, with no more than a
	 * log line, and BuildToAsset only makes new ones. The asset keeps its class name, so MetaSounds that use it still do.
	 */
	UFUNCTION(BlueprintCallable, Category = "BlueprintMCP|Audio")
	static FString OverwriteMetaSound(UMetaSoundSourceBuilder* Builder, UMetaSoundSource* Asset);

	/** Route a submix into another one. Both directions of the link are read-only to Python. */
	UFUNCTION(BlueprintCallable, Category = "BlueprintMCP|Audio")
	static void SetSubmixParent(USoundSubmixWithParentBase* Submix, USoundSubmixBase* Parent);
};
