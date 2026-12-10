#include "BlueprintMCPPropertyText.h"
#include "BehaviorTree/BehaviorTreeTypes.h"
#include "BehaviorTree/ValueOrBBKey.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/PackageName.h"
#include "UObject/PropertyIterator.h"
#if __has_include("Misc/StringOutputDevice.h") // in UnrealString.h on 5.6
#include "Misc/StringOutputDevice.h"
#endif

namespace BPMCPPropertyText
{
	namespace
	{
		const TCHAR* KeyPrefix = TEXT("key:");

		/** The checkbox drawn in front of an optional value (Size Box "Width Override"), or null. */
		const FBoolProperty* ToggleOf(const FProperty* Prop)
		{
			const FString Condition = Prop->GetMetaData(TEXT("EditCondition"));
			const FBoolProperty* Toggle = Condition.IsEmpty() || !Prop->GetOwnerStruct() ? nullptr : FindFProperty<FBoolProperty>(Prop->GetOwnerStruct(), *Condition);
			return Toggle && Toggle->HasMetaData(TEXT("InlineEditConditionToggle")) ? Toggle : nullptr;
		}

		/** "48.000000" -> "48", but never inside quotes. */
		FString TrimZeros(const FString& In)
		{
			FString Out;
			bool bQuoted = false;
			for (int32 i = 0; i < In.Len(); ++i)
			{
				const TCHAR C = In[i];
				if (C == TEXT('"') && (i == 0 || In[i - 1] != TEXT('\\'))) bQuoted = !bQuoted;
				if (bQuoted || C != TEXT('.') || i == 0 || !FChar::IsDigit(In[i - 1]))
				{
					Out.AppendChar(C);
					continue;
				}
				int32 End = i + 1;
				while (End < In.Len() && FChar::IsDigit(In[End])) ++End;
				int32 Last = End;
				while (Last > i + 1 && In[Last - 1] == TEXT('0')) --Last;
				if (Last > i + 1) Out += In.Mid(i, Last - i);
				i = End - 1;
			}
			return Out;
		}

		const UScriptStruct* StructOf(const FProperty* Prop)
		{
			const FStructProperty* Struct = CastField<FStructProperty>(Prop);
			return Struct ? Struct->Struct.Get() : nullptr;
		}

		/** The "Default Value" half of a behavior tree value that may also come from a blackboard key. */
		const FProperty* ValueHalf(const FProperty* Prop)
		{
			const UScriptStruct* Struct = StructOf(Prop);
			return Struct && Struct->IsChildOf(FValueOrBlackboardKeyBase::StaticStruct()) ? Struct->FindPropertyByName(TEXT("DefaultValue")) : nullptr;
		}

		FString ExportValue(const FProperty* Prop, const void* Value, const void* Default, const UObject* Owner)
		{
			FString Out;
			if (const FTextProperty* Text = CastField<FTextProperty>(Prop))
			{
				// Only the words: its localization key is kept for as long as the words stay the same (ImportProps).
				const FText Words = Text->GetPropertyValue(Value);
				if (!Words.IsFromStringTable()) return Words.ToString();
			}
			if (StructOf(Prop) == FBlackboardKeySelector::StaticStruct()) return static_cast<const FBlackboardKeySelector*>(Value)->SelectedKeyName.ToString();
			if (const FProperty* Half = ValueHalf(Prop))
			{
				const FName Key = static_cast<const FValueOrBlackboardKeyBase*>(Value)->GetKey();
				if (!Key.IsNone()) return KeyPrefix + Key.ToString();
				if (!Half->IsA<FStructProperty>()) return ExportValue(Half, Half->ContainerPtrToValuePtr<void>(Value), nullptr, Owner);
			}
			// Structs are written as their difference from the default. Containers are not: items would be compared with the
			// default's item at the same index, and reading that back would need those items to be there already.
			Prop->ExportTextItem_Direct(Out, Value, Prop->IsA<FStructProperty>() ? Default : nullptr, const_cast<UObject*>(Owner), PPF_None);
			return Prop->IsA<FNumericProperty>() || Out.StartsWith(TEXT("(")) ? TrimZeros(Out) : Out;
		}

		FString ImportValue(const FProperty* Prop, void* Address, UObject* Owner, const FString& Value)
		{
			const FTextProperty* Text = CastField<FTextProperty>(Prop);
			if (Text && !Value.StartsWith(TEXT("NSLOCTEXT(")) && !Value.StartsWith(TEXT("INVTEXT(")) && !Value.StartsWith(TEXT("LOCTABLE(")))
			{
				Text->SetPropertyValue(Address, FText::AsCultureInvariant(Value));
				return FString();
			}
			if (StructOf(Prop) == FBlackboardKeySelector::StaticStruct())
			{
				FBlackboardKeySelector* Selector = static_cast<FBlackboardKeySelector*>(Address);
				Selector->SelectedKeyName = FName(*Value);
				Selector->InvalidateResolvedKey();
				return FString();
			}
			if (const FProperty* Half = ValueHalf(Prop))
			{
				FValueOrBlackboardKeyBase* Both = static_cast<FValueOrBlackboardKeyBase*>(Address);
				if (Value.StartsWith(KeyPrefix))
				{
					Both->SetKey(FName(*Value.Mid(FCString::Strlen(KeyPrefix)).TrimStartAndEnd()));
					return FString();
				}
				if (!Half->IsA<FStructProperty>())
				{
					Both->SetKey(NAME_None);
					return ImportValue(Half, Half->ContainerPtrToValuePtr<void>(Address), Owner, Value);
				}
			}
			// CLAUDE-NOTE: Unreal skips an unknown struct member and only logs it, and only when LogExec is verbose. Without
			// this a misspelt member reports success and does nothing. So: make it speak, and count any word as a failure.
			LOG_SCOPE_VERBOSITY_OVERRIDE(LogExec, ELogVerbosity::Verbose);
			FStringOutputDevice Complaints;
			const TCHAR* End = Prop->ImportText_Direct(*Value, Address, Owner, PPF_None, &Complaints);
			while (End && FChar::IsWhitespace(*End)) ++End;
			if (End && !*End && Complaints.IsEmpty()) return FString();
			return FString::Printf(TEXT("'%s' is not a valid %s%s%s"), *Value, *Prop->GetCPPType(),
				Complaints.IsEmpty() ? TEXT("") : TEXT(": "), *Complaints.TrimStartAndEnd());
		}

		bool IsShown(const FProperty* Prop, EScope Scope)
		{
			return Prop->ArrayDim == 1 && Prop->HasAnyPropertyFlags(CPF_Edit)
				&& !Prop->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst | CPF_Deprecated | (Scope == EScope::Template ? CPF_DisableEditOnTemplate : CPF_DisableEditOnInstance))
				&& !Prop->IsA<FDelegateProperty>() && !Prop->IsA<FMulticastDelegateProperty>();
		}
	}

	bool IsTextProperty(const FProperty* Prop, EScope Scope)
	{
		// "Is Variable" is a checkbox of the widget designer itself, not of the Details panel.
		if (Prop->GetFName() == TEXT("bIsVariable") && Prop->ArrayDim == 1) return true;
		return IsShown(Prop, Scope) && !Prop->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference);
	}

	FString ListProps(const UStruct* Struct, EScope Scope)
	{
		TArray<FString> Names;
		for (TFieldIterator<FProperty> It(Struct); It; ++It) if (IsTextProperty(*It, Scope)) Names.Add(It->GetAuthoredName());
		Names.Sort();
		return Names.Num() ? FString::Join(Names, TEXT(", ")) : FString(TEXT("(nothing that can be set)"));
	}

	TArray<FString> HiddenProps(const UStruct* Struct, const void* Container, const void* Defaults, EScope Scope)
	{
		TArray<FString> Names;
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (IsShown(*It, Scope) && !IsTextProperty(*It, Scope) && !It->Identical_InContainer(Container, Defaults)) Names.Add(It->GetAuthoredName());
		}
		return Names;
	}

	TSharedRef<FJsonObject> ExportProps(const UStruct* Struct, const void* Container, const void* Defaults, const UObject* Owner, EScope Scope)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			const FProperty* Prop = *It;
			if (!IsTextProperty(Prop, Scope) || Prop->Identical_InContainer(Container, Defaults)) continue;
			const FString Text = ExportValue(Prop, Prop->ContainerPtrToValuePtr<void>(Container), Prop->ContainerPtrToValuePtr<void>(Defaults), Owner);
			// A key selector also holds what it was resolved to, so it can differ from the default and still say the same.
			if (StructOf(Prop) == FBlackboardKeySelector::StaticStruct()
				&& Text == ExportValue(Prop, Prop->ContainerPtrToValuePtr<void>(Defaults), nullptr, Owner)) continue;
			Out->SetStringField(Prop->GetAuthoredName(), Text);
			// Writing an optional value ticks its checkbox, so one that is set but unticked has to say so.
			const FBoolProperty* Toggle = ToggleOf(Prop);
			if (Toggle && !Toggle->GetPropertyValue_InContainer(Container)) Out->SetStringField(Toggle->GetName(), TEXT("False"));
		}
		return Out;
	}

	FString ImportProps(const UStruct* Struct, void* Container, const void* Defaults, UObject* Owner, const TSharedPtr<FJsonObject>& Props, bool bReplace, EScope Scope)
	{
		TMap<const FProperty*, FString> Values;
		TArray<FString> Bad;
		if (Props.IsValid())
		{
			for (const auto& Pair : Props->Values)
			{
				const FString Name(*Pair.Key);
				const FProperty* Prop = Struct->FindPropertyByName(FName(*Name));
				// Variables of a Blueprint struct have a longer internal name than the one people see.
				for (TFieldIterator<FProperty> It(Struct); !Prop && It; ++It) if (It->GetAuthoredName() == Name) Prop = *It;
				if (Prop && IsTextProperty(Prop, Scope)) Values.Add(Prop, Pair.Value->AsString());
				else Bad.Add(FString::Printf(TEXT("%s has no property '%s'. It has: %s"), *Struct->GetName(), *Name, *ListProps(Struct, Scope)));
			}
		}
		if (Bad.Num()) return FString::Join(Bad, TEXT("; "));
		// CLAUDE-NOTE: a value that already reads the same is not touched at all. Its text is not all of it: a localization
		// key, and any digits after the sixth decimal, would be lost by writing it back.
		TSet<const FProperty*> Same;
		for (const auto& Pair : Values)
		{
			const FString Now = ExportValue(Pair.Key, Pair.Key->ContainerPtrToValuePtr<void>(Container), Pair.Key->ContainerPtrToValuePtr<void>(Defaults), Owner);
			if (Now.Equals(Pair.Value, ESearchCase::CaseSensitive)) Same.Add(Pair.Key);
		}
		if (bReplace)
		{
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				if (IsTextProperty(*It, Scope) && !Same.Contains(*It)) It->CopyCompleteValue_InContainer(Container, Defaults);
			}
		}
		for (const auto& Pair : Values)
		{
			const FString Why = Same.Contains(Pair.Key) ? FString() : ImportValue(Pair.Key, Pair.Key->ContainerPtrToValuePtr<void>(Container), Owner, Pair.Value);
			if (!Why.IsEmpty()) Bad.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key->GetAuthoredName(), *Why));
			const FBoolProperty* Toggle = ToggleOf(Pair.Key);
			if (Toggle && !Values.Contains(Toggle)) Toggle->SetPropertyValue_InContainer(Container, true);
		}
		return FString::Join(Bad, TEXT("; "));
	}

	UClass* FindClass(const FString& Label, const UClass* Base, TConstArrayView<const TCHAR*> Prefixes)
	{
		UClass* Class = nullptr;
		auto Fits = [Base](const UClass* C) { return C && C->IsChildOf(Base); };
		if (Label.Contains(TEXT("/")))
		{
			Class = Label.StartsWith(TEXT("/Script/")) ? LoadObject<UClass>(nullptr, *Label, nullptr, LOAD_NoWarn | LOAD_Quiet) : nullptr;
			if (!Class)
			{
				const FString Package = FPackageName::ObjectPathToPackageName(Label);
				Class = LoadObject<UClass>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package) + TEXT("_C")), nullptr, LOAD_NoWarn | LOAD_Quiet);
			}
			return Fits(Class) ? Class : nullptr;
		}
		for (const TCHAR* Prefix : Prefixes)
		{
			Class = FindFirstObject<UClass>(*(Prefix + Label), EFindFirstObjectOptions::NativeFirst);
			if (Fits(Class)) return Class;
		}
		Class = FindFirstObject<UClass>(*Label, EFindFirstObjectOptions::NativeFirst);
		if (!Fits(Class) && (Label.StartsWith(TEXT("U")) || Label.StartsWith(TEXT("A")))) Class = FindFirstObject<UClass>(*Label.Mid(1), EFindFirstObjectOptions::NativeFirst);
		return Fits(Class) ? Class : nullptr;
	}

	FString ClassLabel(const UClass* Class, TConstArrayView<const TCHAR*> Prefixes)
	{
		if (Class->ClassGeneratedBy) return Class->GetOutermost()->GetName();
		for (const TCHAR* Prefix : Prefixes)
		{
			const FString Name = Class->GetName();
			if (Name.StartsWith(Prefix, ESearchCase::CaseSensitive) && Name.Len() > FCString::Strlen(Prefix)) return Name.Mid(FCString::Strlen(Prefix));
		}
		return Class->GetName();
	}
}
