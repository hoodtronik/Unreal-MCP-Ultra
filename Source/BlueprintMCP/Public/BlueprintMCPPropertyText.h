#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "UObject/UnrealType.h"

/**
 * Property values as the short text a person would write, read and written by name: widgets, behavior tree nodes,
 * gameplay effects, StateTree nodes. Exported because the optional add-on modules use it too.
 */
namespace BPMCPPropertyText
{
	/** Which Details panel a value belongs to: the class defaults, or something placed in a tree or a level. */
	enum class EScope : uint8 { Template, Instance };

	BLUEPRINTMCP_API bool IsTextProperty(const FProperty* Prop, EScope Scope);
	/** Names of everything that can be written, for error messages. */
	BLUEPRINTMCP_API FString ListProps(const UStruct* Struct, EScope Scope);
	/** Every value that differs from the default. Owner is the object that Container is, or is part of. */
	BLUEPRINTMCP_API TSharedRef<FJsonObject> ExportProps(const UStruct* Struct, const void* Container, const void* Defaults, const UObject* Owner, EScope Scope);
	/** Set values by name. bReplace: what is not mentioned goes back to the default. Returns what went wrong, or nothing. */
	BLUEPRINTMCP_API FString ImportProps(const UStruct* Struct, void* Container, const void* Defaults, UObject* Owner, const TSharedPtr<FJsonObject>& Props, bool bReplace, EScope Scope);
	/** Values inside objects of their own, which text cannot show. They are kept, never reset. */
	BLUEPRINTMCP_API TArray<FString> HiddenProps(const UStruct* Struct, const void* Container, const void* Defaults, EScope Scope);

	inline TSharedRef<FJsonObject> ExportProps(const UObject* Object, EScope Scope = EScope::Template)
	{
		return ExportProps(Object->GetClass(), Object, Object->GetClass()->GetDefaultObject(), Object, Scope);
	}
	inline FString ImportProps(UObject* Object, const TSharedPtr<FJsonObject>& Props, bool bReplace, EScope Scope = EScope::Template)
	{
		return ImportProps(Object->GetClass(), Object, Object->GetClass()->GetDefaultObject(), Object, Props, bReplace, Scope);
	}

	/** Native classes by name (with or without one of the prefixes, or U/A), Blueprints by asset path. Null unless it is a Base. */
	BLUEPRINTMCP_API UClass* FindClass(const FString& Label, const UClass* Base, TConstArrayView<const TCHAR*> Prefixes = {});
	/** The shortest label that FindClass takes back. */
	BLUEPRINTMCP_API FString ClassLabel(const UClass* Class, TConstArrayView<const TCHAR*> Prefixes = {});
}
