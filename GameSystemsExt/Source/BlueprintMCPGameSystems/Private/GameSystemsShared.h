#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "BlueprintMCPAssetEdit.h"
#include "BlueprintMCPPropertyText.h"

namespace BPMCPGameSystems
{
	using namespace BPMCPAssetEdit;
	using namespace BPMCPPropertyText;

	inline FString ToJson(const TSharedRef<FJsonObject>& O)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> W = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(O, W);
		return Out;
	}

	inline FString Error(const FString& Msg)
	{
		TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("error"), Msg);
		return ToJson(O);
	}

	/** A request: a JSON body, or the query of a GET as a flat JSON object. */
	inline TSharedPtr<FJsonObject> Parse(const FString& Body)
	{
		TSharedPtr<FJsonObject> O;
		TSharedRef<TJsonReader<>> R = TJsonReaderFactory<>::Create(Body);
		FJsonSerializer::Deserialize(R, O);
		return O;
	}

	FString HandleGetStateTree(const FString& Body);
	FString HandleApplyStateTree(const FString& Body);
	FString HandleListStateTreeNodes(const FString& Body);
	FString HandleViewModels(const FString& Body);
}
