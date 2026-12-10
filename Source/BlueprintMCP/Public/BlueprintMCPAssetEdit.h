#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"

/** Small helpers shared by the "asset as an outline" endpoints, here and in the optional add-on modules. */
namespace BPMCPAssetEdit
{
	using FJsonValues = TArray<TSharedPtr<FJsonValue>>;

	inline FJsonValues Strings(const TArray<FString>& In)
	{
		FJsonValues Out;
		for (const FString& S : In) Out.Add(MakeShared<FJsonValueString>(S));
		return Out;
	}

	/** What is wrong, each with the line of the text it is about (0: the whole). */
	struct FProblems
	{
		FJsonValues Items;
		void Add(int32 Line, const FString& Message)
		{
			TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
			if (Line > 0) P->SetNumberField(TEXT("line"), Line);
			P->SetStringField(TEXT("message"), Message);
			Items.Add(MakeShared<FJsonValueObject>(P));
		}
		bool Any() const { return Items.Num() > 0; }
	};

	inline FString ObjectPath(const FString& Path)
	{
		return Path.Contains(TEXT(".")) ? Path : Path + TEXT(".") + FPackageName::GetShortName(Path);
	}

	template <typename T>
	T* Load(const FString& Path)
	{
		return Path.StartsWith(TEXT("/")) ? LoadObject<T>(nullptr, *ObjectPath(Path), nullptr, LOAD_NoWarn | LOAD_Quiet) : nullptr;
	}

	/** Why a new asset cannot be made here, or nothing. */
	inline FString WhyNotNew(const FString& Path)
	{
		if (!FPackageName::IsValidLongPackageName(Path)) return FString::Printf(TEXT("'%s' is not an asset path like /Game/AI/Guard"), *Path);
		if (FindObject<UObject>(nullptr, *ObjectPath(Path)) || FPackageName::DoesPackageExist(Path)) return FString::Printf(TEXT("'%s' is another kind of asset"), *Path);
		return FString();
	}

	/** Forget a new asset that will not be kept, so its name is free again. */
	inline void Discard(UObject* Asset)
	{
		UPackage* Package = Asset->GetPackage();
		Asset->ClearFlags(RF_Public | RF_Standalone);
		Asset->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
		Asset->MarkAsGarbage();
		Package->SetDirtyFlag(false);
		Package->MarkAsGarbage();
	}
}
