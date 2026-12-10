#include "BlueprintMCPServer.h"
#include "AnimGraphNode_Base.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/Blueprint.h"
#include "Engine/UserDefinedEnum.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "K2Node.h"
#include "K2Node_AddComponent.h"
#include "K2Node_AddPinInterface.h"
#include "K2Node_BreakStruct.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CallParentFunction.h"
#include "K2Node_Composite.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_MakeArray.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_Select.h"
#include "K2Node_Switch.h"
#include "K2Node_SwitchEnum.h"
#include "K2Node_Timeline.h"
#include "K2Node_Tunnel.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "UObject/UObjectIterator.h"

// ============================================================
// Graph text — read a whole Blueprint graph as a spec, and write one back.
//
// CLAUDE-NOTE (2026-12-09): the text itself is parsed and printed in TypeScript (Tools/src/graph-text.ts);
// this file only deals in a JSON spec of nodes + wires. Three rules shape it:
//  - ALL OR NOTHING. The edit runs inside one editor transaction; any failure, or a compile error the
//    Blueprint did not already have, is undone and nothing is saved. build_graph keeps partial results.
//  - A DRY RUN IS THE REAL RUN, undone at the end. So it checks real nodes, pins and the compile.
//  - EXISTING NODES ARE KEPT, never recreated. A node kind this file cannot create (timeline, collapsed
//    graph, anim node) still survives a read-edit-write because its id matches.
// Anything without a dedicated kind is "Node <class> {properties}", so every plain K2Node round-trips.
// ============================================================

#if PLATFORM_WINDOWS
extern int32 TryCompileBlueprintLogSEH(UBlueprint* BP, EBlueprintCompileOptions Opts, FCompilerResultsLog* Log);
#endif
extern UClass* BlueprintMCPCallNodeClass(const UFunction* Function);

// Named, not anonymous: unity builds merge files, and helper names such as ResolvePin exist elsewhere.
namespace BPMCPGraphText
{
	const TCHAR* StandardMacrosPath = TEXT("/Engine/EditorBlueprintResources/StandardMacros.StandardMacros");

	FString NodeTitle(const UEdGraphNode* Node)
	{
		return Node->IsA<UEdGraphNode_Comment>() ? Node->NodeComment : Node->GetNodeTitle(ENodeTitleType::ListView).ToString();
	}

	// ---------------- names <-> objects ----------------

	/** Native types by short name, Blueprint/user types by full path (short names are only findable once loaded). */
	FString TypeObjectLabel(const UObject* Object)
	{
		if (!Object)
		{
			return TEXT("None");
		}
		if (const UClass* Class = Cast<UClass>(Object))
		{
			Object = const_cast<UClass*>(Class)->GetAuthoritativeClass();
		}
		return Object->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn) ? Object->GetName() : Object->GetPathName();
	}

	template <typename T>
	T* FindTypeObject(const FString& Label)
	{
		if (Label.IsEmpty())
		{
			return nullptr;
		}
		if (Label.Contains(TEXT("/")))
		{
			FString Path = Label;
			if (!Path.Contains(TEXT(".")))
			{
				Path += TEXT(".") + FPackageName::GetShortName(Path);
			}
			if (T* Found = LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				return Found;
			}
			return LoadObject<T>(nullptr, *(Path + TEXT("_C")), nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		if (T* Found = FindFirstObject<T>(*Label, EFindFirstObjectOptions::NativeFirst))
		{
			return Found;
		}
		if (T* Found = FindFirstObject<T>(*(Label + TEXT("_C"))))
		{
			return Found;
		}
		// C++ spelling: FVector, AActor, UObject, EMyEnum.
		return Label.Len() > 1 && FChar::IsUpper(Label[1])
			? FindFirstObject<T>(*Label.Mid(1), EFindFirstObjectOptions::NativeFirst) : nullptr;
	}

	FString TerminalLabel(FName Category, FName SubCategory, const UObject* Object)
	{
		using S = UEdGraphSchema_K2;
		if (Category == S::PC_Real) return SubCategory == S::PC_Float ? TEXT("single") : TEXT("float");
		if (Category == S::PC_Boolean) return TEXT("bool");
		if (Category == S::PC_Struct) return TypeObjectLabel(Object);
		if (Category == S::PC_Enum || (Category == S::PC_Byte && Object)) return TEXT("enum:") + TypeObjectLabel(Object);
		if (Category == S::PC_Object || Category == S::PC_Class || Category == S::PC_SoftObject
			|| Category == S::PC_SoftClass || Category == S::PC_Interface)
		{
			return Category.ToString().ToLower() + TEXT(":") + (Object ? TypeObjectLabel(Object) : FString(TEXT("self")));
		}
		return Category.ToString();
	}

	FString TypeLabel(const FEdGraphPinType& Type)
	{
		FString Label = TerminalLabel(Type.PinCategory, Type.PinSubCategory, Type.PinSubCategoryObject.Get());
		if (Type.IsArray()) Label = FString::Printf(TEXT("array<%s>"), *Label);
		else if (Type.IsSet()) Label = FString::Printf(TEXT("set<%s>"), *Label);
		else if (Type.IsMap())
		{
			Label = FString::Printf(TEXT("map<%s,%s>"), *Label, *TerminalLabel(Type.PinValueType.TerminalCategory,
				Type.PinValueType.TerminalSubCategory, Type.PinValueType.TerminalSubCategoryObject.Get()));
		}
		return Type.bIsReference ? Label + TEXT("&") : Label;
	}

	bool ParseTerminal(const FString& InLabel, FName& Category, FName& SubCategory, UObject*& Object)
	{
		using S = UEdGraphSchema_K2;
		const FString Label = InLabel.TrimStartAndEnd();
		const FString Lower = Label.ToLower();
		SubCategory = NAME_None;
		Object = nullptr;
		if (Lower == TEXT("float") || Lower == TEXT("double") || Lower == TEXT("real")) { Category = S::PC_Real; SubCategory = S::PC_Double; return true; }
		if (Lower == TEXT("single")) { Category = S::PC_Real; SubCategory = S::PC_Float; return true; }
		if (Lower == TEXT("bool") || Lower == TEXT("boolean")) { Category = S::PC_Boolean; return true; }
		if (Lower == TEXT("int") || Lower == TEXT("integer") || Lower == TEXT("int32")) { Category = S::PC_Int; return true; }
		if (Lower == TEXT("int64")) { Category = S::PC_Int64; return true; }
		if (Lower == TEXT("byte")) { Category = S::PC_Byte; return true; }
		if (Lower == TEXT("name")) { Category = S::PC_Name; return true; }
		if (Lower == TEXT("string")) { Category = S::PC_String; return true; }
		if (Lower == TEXT("text")) { Category = S::PC_Text; return true; }

		FString Prefix, Rest;
		if (Label.Split(TEXT(":"), &Prefix, &Rest) && !Prefix.Contains(TEXT("/")))
		{
			if (Prefix.Equals(TEXT("enum"), ESearchCase::IgnoreCase))
			{
				// Event inputs store enums as bytes, as the editor's own type picker does.
				Category = S::PC_Byte;
				Object = FindTypeObject<UEnum>(Rest);
				return Object != nullptr;
			}
			for (const FName& C : { S::PC_Object, S::PC_Class, S::PC_SoftObject, S::PC_SoftClass, S::PC_Interface })
			{
				if (Prefix.Equals(C.ToString(), ESearchCase::IgnoreCase))
				{
					Category = C;
					Object = FindTypeObject<UClass>(Rest);
					return Object != nullptr;
				}
			}
			return false;
		}
		if (UScriptStruct* Struct = FindTypeObject<UScriptStruct>(Label)) { Category = S::PC_Struct; Object = Struct; return true; }
		if (UEnum* Enum = FindTypeObject<UEnum>(Label)) { Category = S::PC_Byte; Object = Enum; return true; }
		return false;
	}

	bool ParseType(const FString& InLabel, FEdGraphPinType& Out)
	{
		FString Label = InLabel.TrimStartAndEnd();
		Out = FEdGraphPinType();
		if (Label.RemoveFromEnd(TEXT("&"))) Out.bIsReference = true;
		FString Inner = Label;
		if (Label.EndsWith(TEXT(">")))
		{
			FString Container;
			if (!Label.LeftChop(1).Split(TEXT("<"), &Container, &Inner)) return false;
			if (Container.Equals(TEXT("array"), ESearchCase::IgnoreCase)) Out.ContainerType = EPinContainerType::Array;
			else if (Container.Equals(TEXT("set"), ESearchCase::IgnoreCase)) Out.ContainerType = EPinContainerType::Set;
			else if (Container.Equals(TEXT("map"), ESearchCase::IgnoreCase)) Out.ContainerType = EPinContainerType::Map;
			else return false;
		}
		if (Out.IsMap())
		{
			FString Key, Value;
			UObject* ValueObject = nullptr;
			if (!Inner.Split(TEXT(","), &Key, &Value)) return false;
			if (!ParseTerminal(Value, Out.PinValueType.TerminalCategory, Out.PinValueType.TerminalSubCategory, ValueObject)) return false;
			Out.PinValueType.TerminalSubCategoryObject = ValueObject;
			Inner = Key;
		}
		UObject* Object = nullptr;
		if (!ParseTerminal(Inner, Out.PinCategory, Out.PinSubCategory, Object)) return false;
		Out.PinSubCategoryObject = Object;
		return true;
	}

	// ---------------- pins ----------------

	bool IsExec(const UEdGraphPin* Pin) { return Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

	/** User struct members are named "Health_2_<32 hex>" internally; user enum cases "NewEnumerator3". Nobody can write those. */
	FString RawPinLabel(const UEdGraphPin* Pin)
	{
		const FString Name = Pin->PinName.ToString();
		if (const UK2Node_SwitchEnum* Switch = Cast<UK2Node_SwitchEnum>(Pin->GetOwningNode()))
		{
			if (Cast<UUserDefinedEnum>(Switch->Enum) && Pin->Direction == EGPD_Output && Switch->EnumEntries.Contains(Pin->PinName)
				&& !Pin->PinFriendlyName.IsEmpty())
			{
				return Pin->PinFriendlyName.ToString();
			}
		}
		if (const UK2Node_Select* Select = Cast<UK2Node_Select>(Pin->GetOwningNode()))
		{
			const UUserDefinedEnum* Enum = Cast<UUserDefinedEnum>(Select->GetEnum());
			const int32 Index = Enum && Pin->Direction == EGPD_Input ? Enum->GetIndexByNameString(Name) : INDEX_NONE;
			if (Index != INDEX_NONE) return Enum->GetDisplayNameTextByIndex(Index).ToString();
		}
		if (Name.Len() > 35 && Name[Name.Len() - 33] == TEXT('_'))
		{
			int32 Index = INDEX_NONE;
			const FString WithoutGuid = Name.LeftChop(33);
			FGuid Guid;
			if (FGuid::ParseExact(Name.Right(32), EGuidFormats::Digits, Guid) && WithoutGuid.FindLastChar(TEXT('_'), Index)
				&& Index > 0 && WithoutGuid.Mid(Index + 1).IsNumeric())
			{
				return WithoutGuid.Left(Index);
			}
		}
		return Name;
	}

	FString PinLabel(const UEdGraphPin* Pin)
	{
		const FString Label = RawPinLabel(Pin);
		const FString Name = Pin->PinName.ToString();
		if (Label != Name)
		{
			for (const UEdGraphPin* Other : Pin->GetOwningNode()->Pins)
			{
				if (Other && Other != Pin && Other->Direction == Pin->Direction && !Other->bHidden
					&& (RawPinLabel(Other).Equals(Label, ESearchCase::IgnoreCase) || Other->PinName.ToString().Equals(Label, ESearchCase::IgnoreCase)))
				{
					return Name;
				}
			}
		}
		return Label;
	}

	FString ListPins(const UEdGraphNode* Node, EEdGraphPinDirection Direction)
	{
		TArray<FString> Names;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && !Pin->bHidden && Pin->Direction == Direction)
			{
				Names.Add(FString::Printf(TEXT("%s: %s"), *PinLabel(Pin), *TypeLabel(Pin->PinType)));
			}
		}
		return Names.Num() ? FString::Join(Names, TEXT(", ")) : FString(TEXT("none"));
	}

	UEdGraphPin* FindVisiblePin(const UEdGraphNode* Node, const FString& Name, EEdGraphPinDirection Direction)
	{
		auto First = [&](TFunctionRef<bool(const UEdGraphPin*)> Test) -> UEdGraphPin*
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin && !Pin->bHidden && Pin->Direction == Direction && Test(Pin)) return Pin;
			}
			return nullptr;
		};
		if (Name.IsEmpty())
		{
			// A reroute has one pin each way, and no type until something is wired to it.
			return First([Node](const UEdGraphPin* P) { return IsExec(P) || Node->IsA<UK2Node_Knot>(); });
		}
		if (UEdGraphPin* Pin = First([&](const UEdGraphPin* P) { return P->PinName.ToString() == Name; })) return Pin;
		if (UEdGraphPin* Pin = First([&](const UEdGraphPin* P) { return PinLabel(P).Equals(Name, ESearchCase::IgnoreCase); })) return Pin;

		const FString Lower = Name.ToLower().Replace(TEXT(" "), TEXT("_"));
		if (UEdGraphPin* Pin = First([&](const UEdGraphPin* P) { return P->PinName.ToString().ToLower().Replace(TEXT(" "), TEXT("_")) == Lower; })) return Pin;
		if (UEdGraphPin* Pin = First([&](const UEdGraphPin* P) { return P->PinFriendlyName.ToString().Equals(Name, ESearchCase::IgnoreCase); })) return Pin;
		if (Node->IsA<UK2Node_IfThenElse>() && Direction == EGPD_Output)
		{
			if (Lower == TEXT("true")) return First([](const UEdGraphPin* P) { return P->PinName == UEdGraphSchema_K2::PN_Then; });
			if (Lower == TEXT("false")) return First([](const UEdGraphPin* P) { return P->PinName == UEdGraphSchema_K2::PN_Else; });
		}
		if (Lower == TEXT("target") && Direction == EGPD_Input)
		{
			return First([](const UEdGraphPin* P) { return P->PinName == UEdGraphSchema_K2::PN_Self; });
		}
		return nullptr;
	}

	/**
	 * Find a pin, making it exist when the node supports that: split a struct pin for "Location_X", or add
	 * pins to a Sequence / Switch / Make Array until the named one appears.
	 */
	UEdGraphPin* FindOrGrowPin(UEdGraphNode* Node, const FString& Name, EEdGraphPinDirection Direction, bool bGrow)
	{
		if (UEdGraphPin* Pin = FindVisiblePin(Node, Name, Direction)) return Pin;
		if (!bGrow) return nullptr;

		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		for (int32 Depth = 0; Depth < 3; ++Depth)
		{
			UEdGraphPin* ToSplit = nullptr;
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin && !Pin->bHidden && Pin->Direction == Direction && Pin->LinkedTo.Num() == 0
					&& Name.StartsWith(Pin->PinName.ToString() + TEXT("_")) && Schema->CanSplitStructPin(*Pin))
				{
					ToSplit = Pin;
					break;
				}
			}
			if (!ToSplit) break;
			Node->Modify();
			Schema->SplitPin(ToSplit, /*bNotify=*/false);
			if (UEdGraphPin* Pin = FindVisiblePin(Node, Name, Direction)) return Pin;
		}

		// Make/Break of a big struct (PostProcessSettings) starts with its members hidden; show the one asked for.
		TArray<FOptionalPinFromProperty>* Optional = nullptr;
		if (UK2Node_StructMemberGet* Get = Cast<UK2Node_StructMemberGet>(Node)) Optional = &Get->ShowPinForProperties;
		if (UK2Node_StructMemberSet* Set = Cast<UK2Node_StructMemberSet>(Node)) Optional = &Set->ShowPinForProperties;
		if (Optional)
		{
			for (FOptionalPinFromProperty& Member : *Optional)
			{
				if (!Member.bShowPin && (Member.PropertyName.ToString().Equals(Name, ESearchCase::IgnoreCase)
					|| Member.PropertyFriendlyName.Equals(Name, ESearchCase::IgnoreCase)))
				{
					Node->Modify();
					Member.bShowPin = true;
					Schema->ReconstructNode(*Node);
					return FindVisiblePin(Node, Name, Direction);
				}
			}
			return nullptr;
		}

		// Only names that look like an indexed pin, so a typo does not add 64 pins before it fails.
		const FString Bare = Name.Replace(TEXT("]"), TEXT("")); // Make Array calls them [0], [1]
		const bool bIndexed = Bare.Len() > 0 && (FChar::IsDigit(Bare[Bare.Len() - 1]) || Bare.Len() == 1);
		UK2Node_Switch* Switch = Cast<UK2Node_Switch>(Node);
		IK2Node_AddPinInterface* Adder = Cast<IK2Node_AddPinInterface>(Node);
		if (!bIndexed || (!Switch && !Adder) || Node->IsA<UK2Node_SwitchEnum>()) return nullptr;
		for (int32 Added = 0; Added < 64; ++Added)
		{
			const int32 Before = Node->Pins.Num();
			Node->Modify();
			if (Switch) Switch->AddPinToSwitchNode();
			else if (Adder->CanAddPin()) Adder->AddInputPin();
			if (Node->Pins.Num() <= Before) return nullptr;
			if (UEdGraphPin* Pin = FindVisiblePin(Node, Name, Direction)) return Pin;
		}
		return nullptr;
	}

	// ---------------- pin values ----------------

	const UEnum* PinEnum(const UEdGraphPin* Pin) { return Cast<UEnum>(Pin->PinType.PinSubCategoryObject.Get()); }

	bool IsHardObjectPin(const UEdGraphPin* Pin)
	{
		const FName C = Pin->PinType.PinCategory;
		return C == UEdGraphSchema_K2::PC_Object || C == UEdGraphSchema_K2::PC_Class || C == UEdGraphSchema_K2::PC_Interface;
	}

	bool IsObjectPin(const UEdGraphPin* Pin)
	{
		return IsHardObjectPin(Pin) || Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftObject || Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass;
	}

	bool CanHoldValue(UEdGraphPin* Pin)
	{
		return Pin && Pin->Direction == EGPD_Input && !Pin->bHidden && !Pin->bOrphanedPin && !IsExec(Pin)
			&& Pin->LinkedTo.Num() == 0 && !GetDefault<UEdGraphSchema_K2>()->ShouldHidePinDefaultValue(Pin);
	}

	/** An asset pin with no asset can still carry leftover text ("0"), which means nothing. */
	bool HasOwnValue(UEdGraphPin* Pin)
	{
		return CanHoldValue(Pin) && !GetDefault<UEdGraphSchema_K2>()->DoesDefaultValueMatchAutogenerated(*Pin)
			&& (!IsHardObjectPin(Pin) || Pin->DefaultObject);
	}

	FString ValueLabel(const UEdGraphPin* Pin)
	{
		if (Pin->DefaultObject)
		{
			return Pin->DefaultObject->GetPathName();
		}
		if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Text)
		{
			if (Pin->DefaultTextValue.IsFromStringTable())
			{
				FString Out;
				FTextStringHelper::WriteToBuffer(Out, Pin->DefaultTextValue);
				return Out;
			}
			return Pin->DefaultTextValue.ToString();
		}
		if (const UUserDefinedEnum* Enum = Cast<UUserDefinedEnum>(PinEnum(Pin)))
		{
			const int32 Index = Enum->GetIndexByNameString(Pin->DefaultValue);
			if (Index != INDEX_NONE) return Enum->GetDisplayNameTextByIndex(Index).ToString();
		}
		return Pin->DefaultValue;
	}

	bool SameValue(const UEdGraphPin* Pin, const FString& Value)
	{
		const FString Current = ValueLabel(Pin);
		if (Current.Equals(Value, ESearchCase::CaseSensitive)) return true;
		const FName C = Pin->PinType.PinCategory;
		if (C == UEdGraphSchema_K2::PC_Boolean) return Current.Equals(Value, ESearchCase::IgnoreCase);
		return (C == UEdGraphSchema_K2::PC_Real || C == UEdGraphSchema_K2::PC_Int || C == UEdGraphSchema_K2::PC_Int64
				|| (C == UEdGraphSchema_K2::PC_Byte && !PinEnum(Pin)))
			&& Current.IsNumeric() && Value.IsNumeric() && FCString::Atod(*Current) == FCString::Atod(*Value);
	}

	/** Set a pin's literal. Returns an empty string, or why it could not be set. */
	FString SetValue(UEdGraphPin* Pin, const FString& InValue)
	{
		if (!CanHoldValue(Pin))
		{
			return Pin->LinkedTo.Num() ? FString(TEXT("the pin is wired, so it cannot also hold a value"))
				: FString::Printf(TEXT("a pin of type %s takes a wire, not a value"), *TypeLabel(Pin->PinType));
		}
		if (SameValue(Pin, InValue)) return FString();

		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		FString Value = InValue;
		const bool bNone = Value.IsEmpty() || Value == TEXT("None");
		const bool bClassPin = Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Class || Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass;
		if (IsObjectPin(Pin) && !bNone)
		{
			// CLAUDE-NOTE: the engine accepts an asset path that does not exist and silently stores nothing, so
			// the object is resolved here and a miss is an error.
			UObject* Object = nullptr;
			if (bClassPin) Object = FindTypeObject<UClass>(Value);
			else if (Value.Contains(TEXT("/"))) Object = FindTypeObject<UObject>(Value);
			if (!Object)
			{
				return FString::Printf(TEXT("no %s called '%s' (use the full path, e.g. /Game/Folder/Asset.Asset)"),
					bClassPin ? TEXT("class") : TEXT("asset"), *Value);
			}
			Value = Object->GetPathName();
		}
		else if (const UEnum* Enum = PinEnum(Pin); Enum && !bNone && Enum->GetIndexByNameString(Value) == INDEX_NONE)
		{
			TArray<FString> Names;
			FString Match;
			for (int32 i = 0; i < Enum->NumEnums() - 1; ++i)
			{
				const FString Display = Enum->GetDisplayNameTextByIndex(i).ToString();
				Names.Add(Display);
				if (Display.Equals(Value, ESearchCase::IgnoreCase)) Match = Enum->GetNameStringByIndex(i);
			}
			if (Match.IsEmpty()) return FString::Printf(TEXT("'%s' is not one of: %s"), *Value, *FString::Join(Names, TEXT(", ")));
			Value = Match;
		}

		FString UseValue;
		TObjectPtr<UObject> UseObject = nullptr;
		FText UseText;
		Schema->GetPinDefaultValuesFromString(Pin->PinType, Pin->GetOwningNode(), Value, UseValue, UseObject, UseText);
		const FString Invalid = Schema->IsPinDefaultValid(Pin, UseValue, UseObject, UseText);
		if (!Invalid.IsEmpty()) return Invalid;

		Pin->GetOwningNode()->Modify();
		Schema->TrySetDefaultValue(*Pin, Value, /*bMarkAsModified=*/false);
		return FString();
	}

	// ---------------- node properties ----------------

	/** Properties that belong to the node's own kind, not to graph bookkeeping (position, guid, comment...). */
	bool IsOwnProperty(const FProperty* Prop)
	{
		const UClass* Owner = Prop->GetOwnerClass();
		return Owner && Owner != UObject::StaticClass() && Owner != UEdGraphNode::StaticClass() && Owner != UK2Node::StaticClass()
			&& Owner != UK2Node_EditablePinBase::StaticClass()
			&& !Prop->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated | CPF_DuplicateTransient);
	}

	FString ExportProperty(const FProperty* Prop, const UObject* Node)
	{
		// Not ExportText_InContainer: that writes nothing for a zero or false value, which is a real setting here.
		FString Out;
		Prop->ExportTextItem_Direct(Out, Prop->ContainerPtrToValuePtr<void>(Node), nullptr, const_cast<UObject*>(Node), PPF_None);
		return Out;
	}

	TSharedRef<FJsonObject> PropsJson(const UEdGraphNode* Node, const TSet<FName>& Skip)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		const UObject* Default = Node->GetClass()->GetDefaultObject();
		for (TFieldIterator<FProperty> It(Node->GetClass()); It; ++It)
		{
			if (IsOwnProperty(*It) && !Skip.Contains(It->GetFName()) && !It->Identical_InContainer(Node, Default))
			{
				Out->SetStringField(It->GetName(), ExportProperty(*It, Node));
			}
		}
		return Out;
	}

	/** Returns an error or empty. bOutChanged tells the caller whether the node has to be rebuilt. */
	FString ImportProps(UEdGraphNode* Node, const TSharedPtr<FJsonObject>& Props, bool& bOutChanged)
	{
		bOutChanged = false;
		if (!Props.IsValid()) return FString();
		for (const auto& Pair : Props->Values)
		{
			const FString Name(*Pair.Key);
			if (Name == TEXT("class") || Name == TEXT("types")) continue; // not engine properties; see Create
			FProperty* Prop = Node->GetClass()->FindPropertyByName(FName(*Name));
			if (!Prop || !IsOwnProperty(Prop))
			{
				TArray<FString> Names;
				for (TFieldIterator<FProperty> It(Node->GetClass()); It; ++It)
				{
					if (IsOwnProperty(*It)) Names.Add(It->GetName());
				}
				return FString::Printf(TEXT("%s has no property '%s' (it has: %s)"), *Node->GetClass()->GetName(), *Name,
					Names.Num() ? *FString::Join(Names, TEXT(", ")) : TEXT("none"));
			}
			FString Value = Pair.Value->AsString();
			if (ExportProperty(Prop, Node) == Value) continue;
			if (const FObjectPropertyBase* ObjectProp = CastField<FObjectPropertyBase>(Prop); ObjectProp && Value != TEXT("None") && !Value.Contains(TEXT("'")))
			{
				UObject* Object = FindTypeObject<UObject>(Value);
				if (!Object || !Object->IsA(ObjectProp->PropertyClass))
				{
					return FString::Printf(TEXT("%s: no %s called '%s'"), *Name, *ObjectProp->PropertyClass->GetName(), *Value);
				}
				Value = Object->GetPathName();
			}
			Node->Modify();
			// Exported structs leave out their empty members, so start from empty, not from this node's default.
			Prop->ClearValue_InContainer(Node);
			if (!Prop->ImportText_InContainer(*Value, Node, Node, PPF_None))
			{
				return FString::Printf(TEXT("'%s' is not a valid value for %s (%s)"), *Value, *Name, *Prop->GetCPPType());
			}
			bOutChanged = true;
		}
		return FString();
	}

	// ---------------- describing a node ----------------

	struct FKind
	{
		FString Kind;
		FString Target;
		TSharedPtr<FJsonObject> Props = MakeShared<FJsonObject>();
		/** Cannot be created from text; an existing one is kept when its id is in the text. */
		bool bKeepOnly = false;
	};

	bool IsMacroEntry(const UEdGraphNode* Node)
	{
		return Node->GetClass() == UK2Node_Tunnel::StaticClass() && CastChecked<UK2Node_Tunnel>(Node)->bCanHaveOutputs;
	}
	bool IsMacroExit(const UEdGraphNode* Node)
	{
		return Node->GetClass() == UK2Node_Tunnel::StaticClass() && !IsMacroEntry(Node);
	}

	bool IsKeepOnlyClass(const UClass* Class)
	{
		return Class->IsChildOf<UK2Node_Composite>() || Class->IsChildOf<UK2Node_Timeline>()
			|| Class == UK2Node_Tunnel::StaticClass() || Class->IsChildOf<UK2Node_AddComponent>() /* owns a component template */ || Class->IsChildOf<UAnimGraphNode_Base>();
	}

	bool IsPromotableOperator(const UEdGraphNode* Node) { return Node->GetClass()->GetFName() == TEXT("K2Node_PromotableOperator"); }

	/**
	 * Types a rebuilt node could not work out from its wires: an operator input holding a value of another type than
	 * the function's ("vector * 2.0"), and the class a Make Array or Select holds (its first wire may be a narrower one).
	 */
	FString ExtraTypes(const UEdGraphNode* Node, const UFunction* Function)
	{
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		if (const UK2Node_MakeArray* Array = Cast<UK2Node_MakeArray>(Node))
		{
			const UEdGraphPin* Out = Array->GetOutputPin();
			FEdGraphPinType Element = Out ? Out->PinType : FEdGraphPinType();
			Element.ContainerType = EPinContainerType::None;
			return Out && IsObjectPin(Out) ? TypeLabel(Element) : FString();
		}
		if (const UK2Node_Select* Select = Cast<UK2Node_Select>(Node))
		{
			const UEdGraphPin* Out = Select->GetReturnValuePin();
			FEdGraphPinType Type = Out ? Out->PinType : FEdGraphPinType();
			Type.bIsReference = false;
			return Out && IsObjectPin(Out) ? TypeLabel(Type) : FString();
		}
		TArray<FString> Types;
		if (Function && IsPromotableOperator(Node))
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!Pin || !CanHoldValue(Pin) || Schema->DoesDefaultValueMatchAutogenerated(*Pin)) continue;
				const FProperty* Param = Function->FindPropertyByName(Pin->PinName);
				FEdGraphPinType Type;
				if (!Param || !Schema->ConvertPropertyToPinType(Param, Type) || TypeLabel(Type) != TypeLabel(Pin->PinType))
				{
					Types.Add(Pin->PinName.ToString() + TEXT(": ") + TypeLabel(Pin->PinType));
				}
			}
		}
		return FString::Join(Types, TEXT("; "));
	}

	/** Returns an error or empty. */
	FString ApplyExtraTypes(UEdGraphNode* Node, const FString& Types)
	{
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		FEdGraphPinType Type;
		if (UK2Node_MakeArray* Array = Cast<UK2Node_MakeArray>(Node))
		{
			if (!ParseType(Types, Type)) return FString::Printf(TEXT("unknown type '%s'"), *Types);
			for (UEdGraphPin* Pin : Node->Pins)
			{
				const EPinContainerType Container = Pin->PinType.ContainerType;
				Pin->PinType = Type;
				Pin->PinType.ContainerType = Container;
			}
			return FString();
		}
		if (UK2Node_Select* Select = Cast<UK2Node_Select>(Node))
		{
			if (!ParseType(Types, Type)) return FString::Printf(TEXT("unknown type '%s'"), *Types);
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin != Select->GetIndexPin()) Pin->PinType = Type;
			}
			return FString();
		}
		TArray<FString> Items;
		Types.ParseIntoArray(Items, TEXT(";"));
		for (const FString& Item : Items)
		{
			FString Name, Label;
			UEdGraphPin* Pin = Item.Split(TEXT(":"), &Name, &Label) ? Node->FindPin(FName(*Name.TrimStartAndEnd()), EGPD_Input) : nullptr;
			if (!Pin || !IsPromotableOperator(Node) || !ParseType(Label, Type)) return FString::Printf(TEXT("types: '%s' does not fit this node"), *Item);
			Pin->PinType = Type;
			Schema->SetPinAutogeneratedDefaultValueBasedOnType(Pin);
		}
		return FString();
	}

	FKind DescribeKind(const UBlueprint* BP, const UEdGraphNode* Node)
	{
		const UClass* Class = Node->GetClass();
		auto Bare = [](const TCHAR* Kind, const FString& Target)
		{
			FKind K;
			K.Kind = Kind;
			K.Target = Target;
			return K;
		};
		// With the node's remaining non-default properties; Skip names the ones the target already says.
		auto Full = [&](const TCHAR* Kind, const FString& Target, const TSet<FName>& Skip)
		{
			FKind K = Bare(Kind, Target);
			K.Props = PropsJson(Node, Skip);
			return K;
		};

		if (Class == UEdGraphNode_Comment::StaticClass()) return Full(TEXT("Comment"), Node->NodeComment, {});
		if (Class->IsChildOf<UK2Node_FunctionEntry>() || IsMacroEntry(Node)) return Bare(TEXT("Entry"), FString());
		if (Class->IsChildOf<UK2Node_FunctionResult>() || IsMacroExit(Node)) return Bare(TEXT("Return"), FString());
		if (IsKeepOnlyClass(Class))
		{
			FKind K = Bare(TEXT("Node"), Class->GetName()); // its properties are internal pointers, meaningless as text
			K.bKeepOnly = true;
			return K;
		}
		if (Class == UK2Node_IfThenElse::StaticClass()) return Bare(TEXT("Branch"), FString());
		if (Class == UK2Node_ExecutionSequence::StaticClass()) return Bare(TEXT("Sequence"), FString());
		if (Class == UK2Node_Knot::StaticClass()) return Bare(TEXT("Reroute"), FString());
		if (Class == UK2Node_CustomEvent::StaticClass())
		{
			return Full(TEXT("CustomEvent"), CastChecked<UK2Node_CustomEvent>(Node)->CustomFunctionName.ToString(),
				{ TEXT("CustomFunctionName"), TEXT("EventReference"), TEXT("bOverrideFunction") });
		}
		if (Class == UK2Node_Event::StaticClass())
		{
			const UK2Node_Event* Event = CastChecked<UK2Node_Event>(Node);
			if (Event->bOverrideFunction) return Bare(TEXT("Event"), Event->EventReference.GetMemberName().ToString());
		}
		if (const UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(Node))
		{
			if (const UFunction* Function = Call->GetTargetFunction())
			{
				const TSet<FName> Skip = { TEXT("FunctionReference"), TEXT("bDefaultsToPureFunc"), TEXT("bWantsEnumToExecExpansion"), TEXT("OperationName") };
				if (Class == UK2Node_CallParentFunction::StaticClass()) return Full(TEXT("CallParent"), Function->GetName(), Skip);
				const FString Owner = Call->FunctionReference.IsSelfContext() ? FString(TEXT("Self")) : TypeObjectLabel(Function->GetOwnerClass());
				FKind K = Full(TEXT("Call"), Owner + TEXT(".") + Function->GetName(), Skip);
				if (Class != BlueprintMCPCallNodeClass(Function)) K.Props->SetStringField(TEXT("class"), Class->GetName());
				const FString Types = ExtraTypes(Node, Function);
				if (!Types.IsEmpty()) K.Props->SetStringField(TEXT("types"), Types);
				return K;
			}
		}
		if (Class == UK2Node_VariableGet::StaticClass() || Class == UK2Node_VariableSet::StaticClass())
		{
			const UK2Node_Variable* Var = CastChecked<UK2Node_Variable>(Node);
			const bool bGet = Class == UK2Node_VariableGet::StaticClass();
			const FString Name = Var->GetVarNameString();
			const TSet<FName> Skip = { TEXT("VariableReference"), TEXT("SelfContextInfo") };
			if (Var->VariableReference.IsLocalScope()) return Full(bGet ? TEXT("GetLocal") : TEXT("SetLocal"), Name, Skip);
			if (Var->VariableReference.IsSelfContext()) return Full(bGet ? TEXT("Get") : TEXT("Set"), Name, Skip);
			if (const UClass* Source = Var->GetVariableSourceClass())
			{
				return Full(bGet ? TEXT("Get") : TEXT("Set"), TypeObjectLabel(Source) + TEXT(".") + Name, Skip);
			}
		}
		if (Class == UK2Node_DynamicCast::StaticClass())
		{
			const UK2Node_DynamicCast* CastNode = CastChecked<UK2Node_DynamicCast>(Node);
			if (CastNode->TargetType)
			{
				// "pure" in the target rather than the PureState property, so the text is the same on every engine version.
				return Bare(TEXT("Cast"), TypeObjectLabel(CastNode->TargetType) + (CastNode->IsNodePure() ? TEXT(" pure") : TEXT("")));
			}
		}
		if (Class == UK2Node_MakeStruct::StaticClass() || Class == UK2Node_BreakStruct::StaticClass())
		{
			const UK2Node_StructOperation* Op = CastChecked<UK2Node_StructOperation>(Node);
			if (Op->StructType)
			{
				return Bare(Class == UK2Node_MakeStruct::StaticClass() ? TEXT("Make") : TEXT("Break"), TypeObjectLabel(Op->StructType));
			}
		}
		if (Class == UK2Node_SwitchEnum::StaticClass())
		{
			const UK2Node_SwitchEnum* Switch = CastChecked<UK2Node_SwitchEnum>(Node);
			if (Switch->Enum)
			{
				return Full(TEXT("SwitchEnum"), TypeObjectLabel(Switch->Enum),
					{ TEXT("Enum"), TEXT("EnumEntries"), TEXT("EnumFriendlyNames"), TEXT("FunctionName"), TEXT("FunctionClass") });
			}
		}
		if (Class == UK2Node_MacroInstance::StaticClass())
		{
			if (const UEdGraph* Macro = CastChecked<UK2Node_MacroInstance>(Node)->GetMacroGraph())
			{
				const UBlueprint* Owner = FBlueprintEditorUtils::FindBlueprintForGraph(Macro);
				if (Owner == BP) return Bare(TEXT("Macro"), TEXT("Self.") + Macro->GetName());
				if (Owner && Owner->GetPathName() == StandardMacrosPath) return Bare(TEXT("Macro"), Macro->GetName());
				return Bare(TEXT("Macro"), Macro->GetPathName());
			}
		}
		FKind K = Full(TEXT("Node"), Class->GetName(), {});
		const FString Types = ExtraTypes(Node, nullptr);
		if (!Types.IsEmpty()) K.Props->SetStringField(TEXT("types"), Types);
		return K;
	}

	TArray<TSharedPtr<FJsonValue>> ParamsJson(const UEdGraphNode* Node)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		if (const UK2Node_EditablePinBase* Editable = Cast<UK2Node_EditablePinBase>(Node))
		{
			for (const TSharedPtr<FUserPinInfo>& Pin : Editable->UserDefinedPins)
			{
				TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Pin->PinName.ToString());
				P->SetStringField(TEXT("type"), TypeLabel(Pin->PinType));
				Out.Add(MakeShared<FJsonValueObject>(P));
			}
		}
		return Out;
	}

	FString StateLabel(const UEdGraphNode* Node)
	{
		switch (Node->GetDesiredEnabledState())
		{
			case ENodeEnabledState::Disabled: return TEXT("disabled");
			case ENodeEnabledState::DevelopmentOnly: return TEXT("devonly");
			default: return TEXT("enabled");
		}
	}

	/**
	 * CLAUDE-NOTE: greyed-out stub events (BeginPlay/Tick placed by the editor) are left out on purpose. They do
	 * nothing, and listing them would make "replace" treat an empty graph as having content.
	 */
	TSharedRef<FJsonObject> DescribeGraph(const UBlueprint* BP, UEdGraph* Graph, bool bPins)
	{
		TArray<TSharedPtr<FJsonValue>> Nodes, Wires;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Node || Node->IsAutomaticallyPlacedGhostNode()) continue;
			const FKind Kind = DescribeKind(BP, Node);
			TSharedRef<FJsonObject> N = MakeShared<FJsonObject>();
			N->SetStringField(TEXT("id"), Node->NodeGuid.ToString());
			N->SetStringField(TEXT("kind"), Kind.Kind);
			N->SetStringField(TEXT("target"), Kind.Target);
			N->SetStringField(TEXT("title"), NodeTitle(Node));
			if (Kind.bKeepOnly) N->SetBoolField(TEXT("keepOnly"), true);
			if (Kind.Props->Values.Num()) N->SetObjectField(TEXT("props"), Kind.Props);
			const TArray<TSharedPtr<FJsonValue>> Params = ParamsJson(Node);
			if (Params.Num()) N->SetArrayField(TEXT("params"), Params);
			N->SetNumberField(TEXT("x"), Node->NodePosX);
			N->SetNumberField(TEXT("y"), Node->NodePosY);
			if (Kind.Kind == TEXT("Comment"))
			{
				N->SetNumberField(TEXT("w"), Node->NodeWidth);
				N->SetNumberField(TEXT("h"), Node->NodeHeight);
			}
			else if (!Node->NodeComment.IsEmpty())
			{
				N->SetStringField(TEXT("note"), Node->NodeComment);
			}
			N->SetStringField(TEXT("state"), StateLabel(Node));
			if (Node->bHasCompilerMessage && Node->ErrorType <= EMessageSeverity::Error) N->SetStringField(TEXT("compileError"), Node->ErrorMsg);

			TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!Pin) continue;
				if (HasOwnValue(Pin))
				{
					Values->SetStringField(PinLabel(Pin), ValueLabel(Pin));
				}
				if (Pin->Direction != EGPD_Output || Pin->bHidden) continue;
				for (const UEdGraphPin* To : Pin->LinkedTo)
				{
					// Old assets can hold a wire to a hidden pin (a "self" that went away). It does nothing; leave it be.
					if (!To || !To->GetOwningNodeUnchecked() || To->bHidden) continue;
					TSharedRef<FJsonObject> W = MakeShared<FJsonObject>();
					W->SetStringField(TEXT("from"), Node->NodeGuid.ToString());
					W->SetStringField(TEXT("fromPin"), PinLabel(Pin));
					W->SetStringField(TEXT("to"), To->GetOwningNode()->NodeGuid.ToString());
					W->SetStringField(TEXT("toPin"), PinLabel(To));
					W->SetBoolField(TEXT("exec"), IsExec(Pin));
					// "a -> b" in the text means first execution pin to first execution pin.
					W->SetBoolField(TEXT("plainFrom"), FindVisiblePin(Node, FString(), EGPD_Output) == Pin);
					W->SetBoolField(TEXT("plainTo"), FindVisiblePin(To->GetOwningNode(), FString(), EGPD_Input) == To);
					Wires.Add(MakeShared<FJsonValueObject>(W));
				}
			}
			if (Values->Values.Num()) N->SetObjectField(TEXT("values"), Values);
			if (bPins)
			{
				N->SetStringField(TEXT("inputs"), ListPins(Node, EGPD_Input));
				N->SetStringField(TEXT("outputs"), ListPins(Node, EGPD_Output));
			}
			Nodes.Add(MakeShared<FJsonValueObject>(N));
		}
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("blueprint"), BP->GetPathName());
		Out->SetStringField(TEXT("graph"), Graph->GetName());
		Out->SetArrayField(TEXT("nodes"), Nodes);
		Out->SetArrayField(TEXT("wires"), Wires);
		return Out;
	}

	/** State of the graph for before/after comparison: independent of link order and of compiler messages. */
	FString Fingerprint(const UBlueprint* BP, UEdGraph* Graph)
	{
		TArray<FString> Lines;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Node) continue;
			const FKind K = DescribeKind(BP, Node);
			const FString Id = Node->NodeGuid.ToString();
			FString Line = FString::Printf(TEXT("%s|%s|%s|%d,%d,%d,%d|%s|%s|%d"), *Id, *K.Kind, *K.Target, Node->NodePosX, Node->NodePosY,
				Node->NodeWidth, Node->NodeHeight, *Node->NodeComment, *StateLabel(Node), Node->IsAutomaticallyPlacedGhostNode() ? 1 : 0);
			for (const auto& P : K.Props->Values) Line += TEXT("|") + FString(*P.Key) + TEXT("=") + P.Value->AsString();
			Lines.Add(Line);
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!Pin) continue;
				// CLAUDE-NOTE: only values that count. A compile may refresh the unused value of a wired pin or an automatic
				// default (the struct's defaults changed since the asset was saved), which is neither an edit nor a failed undo.
				const FString Value = Pin->LinkedTo.Num() > 0 || GetDefault<UEdGraphSchema_K2>()->DoesDefaultValueMatchAutogenerated(*Pin) ? FString() : ValueLabel(Pin);
				const FString PinId = Id + (Pin->Direction == EGPD_Input ? TEXT("<") : TEXT(">")) + Pin->PinName.ToString();
				Lines.Add(PinId + TEXT(":") + TypeLabel(Pin->PinType) + TEXT("=") + Value);
				for (const UEdGraphPin* To : Pin->LinkedTo)
				{
					if (To && To->GetOwningNodeUnchecked())
					{
						Lines.Add(PinId + TEXT("->") + To->GetOwningNode()->NodeGuid.ToString() + TEXT(".") + To->PinName.ToString());
					}
				}
			}
		}
		Lines.Sort();
		return FString::Join(Lines, TEXT("\n"));
	}

	// ---------------- creating a node ----------------

	bool SplitMember(const FString& Target, FString& Owner, FString& Member)
	{
		return Target.Split(TEXT("."), &Owner, &Member, ESearchCase::CaseSensitive, ESearchDir::FromEnd) && !Owner.IsEmpty() && !Member.IsEmpty();
	}

	UClass* SelfClass(const UBlueprint* BP)
	{
		return BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass.Get() : BP->GeneratedClass.Get();
	}

	const UFunction* FindFunction(const UBlueprint* BP, const FString& Target, FString& OutError)
	{
		FString Owner, Member;
		if (SplitMember(Target, Owner, Member))
		{
			const UClass* Class = Owner == TEXT("Self") ? SelfClass(BP) : FindTypeObject<UClass>(Owner);
			if (!Class)
			{
				OutError = FString::Printf(TEXT("class '%s' not found (Blueprint classes need their path, e.g. /Game/BP/BP_Door.BP_Door_C)"), *Owner);
				return nullptr;
			}
			const UFunction* Function = Class->FindFunctionByName(FName(*Member));
			// The editor shows "Get Actor Location"; the function is K2_GetActorLocation.
			if (!Function) Function = Class->FindFunctionByName(FName(*(TEXT("K2_") + Member)));
			if (!Function) OutError = FString::Printf(TEXT("'%s' has no function '%s' (list_functions shows them)"), *Owner, *Member);
			return Function;
		}
		for (const FString& Name : { Target, TEXT("K2_") + Target })
		{
			if (const UFunction* Function = SelfClass(BP)->FindFunctionByName(FName(*Name))) return Function;
		}
		// Bare name: only function libraries, and only when exactly one has it. Guessing binds the wrong function.
		TArray<const UFunction*> Found;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			if (It->IsChildOf(UBlueprintFunctionLibrary::StaticClass()) && !It->HasAnyClassFlags(CLASS_NewerVersionExists) && !It->GetName().StartsWith(TEXT("SKEL_")))
			{
				if (const UFunction* Function = It->FindFunctionByName(FName(*Target), EIncludeSuperFlag::ExcludeSuper)) Found.Add(Function);
			}
		}
		if (Found.Num() == 1) return Found[0];
		if (Found.Num() == 0)
		{
			OutError = FString::Printf(TEXT("function '%s' not found; write it as Class.Function"), *Target);
			return nullptr;
		}
		TArray<FString> Names;
		for (const UFunction* F : Found) Names.Add(TypeObjectLabel(F->GetOwnerClass()) + TEXT(".") + F->GetName());
		OutError = FString::Printf(TEXT("'%s' is ambiguous: %s"), *Target, *FString::Join(Names, TEXT(", ")));
		return nullptr;
	}

	const UFunction* FindOverridable(const UBlueprint* BP, const FString& Name)
	{
		for (const FString& Candidate : { Name, TEXT("Receive") + Name })
		{
			if (BP->ParentClass)
			{
				if (const UFunction* F = BP->ParentClass->FindFunctionByName(FName(*Candidate))) return F;
			}
			for (const FBPInterfaceDescription& Interface : BP->ImplementedInterfaces)
			{
				if (Interface.Interface)
				{
					if (const UFunction* F = Interface.Interface->FindFunctionByName(FName(*Candidate))) return F;
				}
			}
		}
		return nullptr;
	}

	UEdGraph* FindMacro(const UBlueprint* BP, const FString& Target)
	{
		const UBlueprint* Library = nullptr;
		FString Name = Target;
		if (Name.RemoveFromStart(TEXT("Self.")))
		{
			Library = BP;
		}
		else if (Target.Contains(TEXT("/")))
		{
			FString Path;
			if (Target.Split(TEXT(":"), &Path, &Name)) Library = LoadObject<UBlueprint>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		else
		{
			Library = LoadObject<UBlueprint>(nullptr, StandardMacrosPath);
		}
		if (Library)
		{
			for (UEdGraph* Graph : Library->MacroGraphs)
			{
				if (Graph && Graph->GetName().Equals(Name, ESearchCase::IgnoreCase)) return Graph;
			}
		}
		return nullptr;
	}

	/** Give a fresh "+"-style operator node the types of its function; it would otherwise start as wildcards that reject values. */
	void TypeOperatorPins(UK2Node_CallFunction* Call, const UFunction* Function)
	{
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			UEdGraphPin* Pin = Call->FindPin(It->GetFName());
			FEdGraphPinType Type;
			if (Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard && Schema->ConvertPropertyToPinType(*It, Type))
			{
				Pin->PinType = Type;
				Schema->SetPinAutogeneratedDefaultValueBasedOnType(Pin);
			}
		}
	}

	struct FEdit
	{
		UBlueprint* BP = nullptr;
		UEdGraph* Graph = nullptr;
		bool bReplace = false;
		TArray<TSharedPtr<FJsonValue>> Problems;

		void Fail(const TSharedPtr<FJsonObject>& Item, const FString& Message)
		{
			TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
			double Line = 0;
			if (Item.IsValid() && Item->TryGetNumberField(TEXT("line"), Line)) P->SetNumberField(TEXT("line"), Line);
			P->SetStringField(TEXT("message"), Message);
			Problems.Add(MakeShared<FJsonValueObject>(P));
		}

		UEdGraphNode* FindById(const FString& Id, FString& OutError) const
		{
			UEdGraphNode* Found = nullptr;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (Node && Node->NodeGuid.ToString().StartsWith(Id, ESearchCase::IgnoreCase))
				{
					if (Found)
					{
						OutError = FString::Printf(TEXT("id #%s matches more than one node; use more of it"), *Id);
						return nullptr;
					}
					Found = Node;
				}
			}
			if (!Found)
			{
				OutError = FString::Printf(TEXT("no node #%s in this graph (it may have changed; read it again). To make a new node, leave out the id"), *Id);
			}
			return Found;
		}

		UEdGraphNode* Create(const FString& Kind, const FString& InTarget, const TSharedPtr<FJsonObject>& Spec, FString& OutError)
		{
			const TSharedPtr<FJsonObject>* PropsPtr = nullptr;
			Spec->TryGetObjectField(TEXT("props"), PropsPtr);
			const TSharedPtr<FJsonObject> Props = PropsPtr ? *PropsPtr : nullptr;
			FString Target = InTarget;

			UClass* Class = nullptr;
			TFunction<void(UEdGraphNode*)> Configure = [](UEdGraphNode*) {}; // before the pins exist
			TFunction<void(UEdGraphNode*)> Finish = [](UEdGraphNode*) {};    // after

			if (Kind == TEXT("Branch"))
			{
				Class = UK2Node_IfThenElse::StaticClass();
			}
			else if (Kind == TEXT("Sequence"))
			{
				Class = UK2Node_ExecutionSequence::StaticClass();
			}
			else if (Kind == TEXT("Reroute"))
			{
				Class = UK2Node_Knot::StaticClass();
			}
			else if (Kind == TEXT("Comment"))
			{
				Class = UEdGraphNode_Comment::StaticClass();
				Finish = [Target](UEdGraphNode* N) { N->NodeComment = Target; N->NodeWidth = 400; N->NodeHeight = 200; };
			}
			else if (Kind == TEXT("Return"))
			{
				if (GetDefault<UEdGraphSchema_K2>()->GetGraphType(Graph) != GT_Function)
				{
					OutError = TEXT("only a function graph can have a new Return node");
					return nullptr;
				}
				Class = UK2Node_FunctionResult::StaticClass();
			}
			else if (Kind == TEXT("Entry"))
			{
				OutError = TEXT("this graph has no other Entry node");
				return nullptr;
			}
			else if (Kind == TEXT("Call") || Kind == TEXT("CallParent"))
			{
				const bool bParent = Kind == TEXT("CallParent");
				const UFunction* Function = bParent ? FindOverridable(BP, Target) : FindFunction(BP, Target, OutError);
				if (!Function)
				{
					if (bParent) OutError = FString::Printf(TEXT("the parent class has no function '%s'"), *Target);
					return nullptr;
				}
				Class = bParent ? UK2Node_CallParentFunction::StaticClass() : BlueprintMCPCallNodeClass(Function);
				FString ClassName;
				if (Props.IsValid() && Props->TryGetStringField(TEXT("class"), ClassName))
				{
					Class = FindTypeObject<UClass>(ClassName);
					if (!Class || !Class->IsChildOf<UK2Node_CallFunction>())
					{
						OutError = FString::Printf(TEXT("'%s' is not a function call node class"), *ClassName);
						return nullptr;
					}
				}
				// Some internal functions are only offered through their own node class (Get Editor Property).
				const bool bOwnNode = !ClassName.IsEmpty() && Class != UK2Node_CallFunction::StaticClass() && Function->HasMetaData(TEXT("BlueprintInternalUseOnly"));
				if (!bParent && !bOwnNode && !UEdGraphSchema_K2::CanUserKismetCallFunction(Function))
				{
					OutError = FString::Printf(TEXT("'%s' cannot be called from a Blueprint"), *Target);
					return nullptr;
				}
				Configure = [Function](UEdGraphNode* N) { CastChecked<UK2Node_CallFunction>(N)->SetFromFunction(Function); };
				Finish = [Function](UEdGraphNode* N)
				{
					if (IsPromotableOperator(N)) TypeOperatorPins(CastChecked<UK2Node_CallFunction>(N), Function);
				};
			}
			else if (Kind == TEXT("Get") || Kind == TEXT("Set"))
			{
				FString Owner, Name;
				const bool bQualified = SplitMember(Target, Owner, Name);
				if (!bQualified) Name = Target;
				const bool bExternal = bQualified && Owner != TEXT("Self");
				UClass* OwnerClass = bExternal ? FindTypeObject<UClass>(Owner) : SelfClass(BP);
				if (!OwnerClass)
				{
					OutError = FString::Printf(TEXT("class '%s' not found"), *Owner);
					return nullptr;
				}
				const FProperty* Prop = FindFProperty<FProperty>(OwnerClass, FName(*Name));
				if (!Prop || !Prop->HasAnyPropertyFlags(CPF_BlueprintVisible))
				{
					OutError = FString::Printf(TEXT("no variable '%s' on %s (add_variable creates one; a function's own variables use %sLocal)"),
						*Name, bExternal ? *Owner : TEXT("this Blueprint"), *Kind);
					return nullptr;
				}
				Class = Kind == TEXT("Get") ? UK2Node_VariableGet::StaticClass() : UK2Node_VariableSet::StaticClass();
				Configure = [Prop, bExternal, OwnerClass](UEdGraphNode* N)
				{
					CastChecked<UK2Node_Variable>(N)->SetFromProperty(Prop, !bExternal, OwnerClass->GetAuthoritativeClass());
				};
			}
			else if (Kind == TEXT("GetLocal") || Kind == TEXT("SetLocal"))
			{
				const UEdGraph* Top = FBlueprintEditorUtils::GetTopLevelGraph(Graph);
				const FBPVariableDescription* Var = FBlueprintEditorUtils::FindLocalVariable(BP, Top, FName(*Target));
				const UFunction* Function = SelfClass(BP)->FindFunctionByName(Top->GetFName());
				// Function inputs can be read like local variables too.
				if (!Var && !(Function && FindFProperty<FProperty>(Function, FName(*Target))))
				{
					OutError = FString::Printf(TEXT("'%s' has no local variable or input '%s'"), *Top->GetName(), *Target);
					return nullptr;
				}
				Class = Kind == TEXT("GetLocal") ? UK2Node_VariableGet::StaticClass() : UK2Node_VariableSet::StaticClass();
				const FGuid Guid = Var ? Var->VarGuid : FGuid();
				const FString Scope = Top->GetName();
				Configure = [Target, Scope, Guid](UEdGraphNode* N)
				{
					CastChecked<UK2Node_Variable>(N)->VariableReference.SetLocalMember(FName(*Target), Scope, Guid);
				};
			}
			else if (Kind == TEXT("Cast"))
			{
				const bool bPure = Target.RemoveFromEnd(TEXT(" pure"));
				UClass* To = FindTypeObject<UClass>(Target);
				if (!To)
				{
					OutError = FString::Printf(TEXT("class '%s' not found"), *Target);
					return nullptr;
				}
				Class = UK2Node_DynamicCast::StaticClass();
				Configure = [To](UEdGraphNode* N) { CastChecked<UK2Node_DynamicCast>(N)->TargetType = To; };
				Finish = [bPure](UEdGraphNode* N) { CastChecked<UK2Node_DynamicCast>(N)->SetPurity(bPure); };
			}
			else if (Kind == TEXT("Make") || Kind == TEXT("Break"))
			{
				UScriptStruct* Struct = FindTypeObject<UScriptStruct>(Target);
				if (!Struct)
				{
					OutError = FString::Printf(TEXT("struct '%s' not found"), *Target);
					return nullptr;
				}
				Class = Kind == TEXT("Make") ? UK2Node_MakeStruct::StaticClass() : UK2Node_BreakStruct::StaticClass();
				Configure = [Struct](UEdGraphNode* N) { CastChecked<UK2Node_StructOperation>(N)->StructType = Struct; };
			}
			else if (Kind == TEXT("SwitchEnum"))
			{
				UEnum* Enum = FindTypeObject<UEnum>(Target);
				if (!Enum)
				{
					OutError = FString::Printf(TEXT("enum '%s' not found"), *Target);
					return nullptr;
				}
				Class = UK2Node_SwitchEnum::StaticClass();
				Configure = [Enum](UEdGraphNode* N) { CastChecked<UK2Node_SwitchEnum>(N)->SetEnum(Enum); };
			}
			else if (Kind == TEXT("Macro"))
			{
				UEdGraph* Macro = FindMacro(BP, Target);
				if (!Macro)
				{
					OutError = FString::Printf(TEXT("macro '%s' not found (engine macros by name, e.g. ForEachLoop; this Blueprint's as Self.Name; others as /Game/Lib.Lib:Name)"), *Target);
					return nullptr;
				}
				Class = UK2Node_MacroInstance::StaticClass();
				Configure = [Macro](UEdGraphNode* N) { CastChecked<UK2Node_MacroInstance>(N)->SetMacroGraph(Macro); };
			}
			else if (Kind == TEXT("Event"))
			{
				const UFunction* Function = FindOverridable(BP, Target);
				if (!Function || !UEdGraphSchema_K2::FunctionCanBePlacedAsEvent(Function))
				{
					OutError = FString::Printf(TEXT("'%s' is not an event this Blueprint can implement (a new event of your own is CustomEvent)"), *Target);
					return nullptr;
				}
				if (FBlueprintEditorUtils::FindOverrideForFunction(BP, Function->GetOwnerClass(), Function->GetFName()))
				{
					OutError = FString::Printf(TEXT("event '%s' is already implemented in another graph of this Blueprint"), *Target);
					return nullptr;
				}
				Class = UK2Node_Event::StaticClass();
				Configure = [Function](UEdGraphNode* N)
				{
					UK2Node_Event* Event = CastChecked<UK2Node_Event>(N);
					Event->EventReference.SetFromField<UFunction>(Function, false);
					Event->bOverrideFunction = true;
				};
			}
			else if (Kind == TEXT("CustomEvent"))
			{
				if (Target.IsEmpty())
				{
					OutError = TEXT("CustomEvent needs a name");
					return nullptr;
				}
				if (FBlueprintEditorUtils::FindCustomEventNode(BP, FName(*Target)) || SelfClass(BP)->FindFunctionByName(FName(*Target)))
				{
					OutError = FString::Printf(TEXT("this Blueprint already has an event or function called '%s'"), *Target);
					return nullptr;
				}
				TArray<TPair<FName, FEdGraphPinType>> Params;
				const TArray<TSharedPtr<FJsonValue>>* ParamArray = nullptr;
				if (Spec->TryGetArrayField(TEXT("params"), ParamArray))
				{
					for (const TSharedPtr<FJsonValue>& V : *ParamArray)
					{
						const FString Label = V->AsObject()->GetStringField(TEXT("type"));
						FEdGraphPinType Type;
						if (!ParseType(Label, Type))
						{
							OutError = FString::Printf(TEXT("unknown type '%s' (bool, int, float, string, name, text, Vector, object:Actor, class:Actor, enum:EName, array<int>, map<name,float>...)"), *Label);
							return nullptr;
						}
						Params.Emplace(FName(*V->AsObject()->GetStringField(TEXT("name"))), Type);
					}
				}
				Class = UK2Node_CustomEvent::StaticClass();
				Configure = [Target](UEdGraphNode* N) { CastChecked<UK2Node_CustomEvent>(N)->CustomFunctionName = FName(*Target); };
				Finish = [Params](UEdGraphNode* N)
				{
					for (const auto& P : Params) CastChecked<UK2Node_CustomEvent>(N)->CreateUserDefinedPin(P.Key, P.Value, EGPD_Output, false);
				};
			}
			else if (Kind == TEXT("Node"))
			{
				Class = FindTypeObject<UClass>(Target);
				if (!Class || !Class->IsChildOf<UK2Node>()) Class = FindTypeObject<UClass>(TEXT("K2Node_") + Target);
				if (!Class || !Class->IsChildOf<UK2Node>() || Class->HasAnyClassFlags(CLASS_Abstract))
				{
					OutError = FString::Printf(TEXT("'%s' is not a Blueprint node class"), *Target);
					return nullptr;
				}
				if (IsKeepOnlyClass(Class) || Class->IsChildOf<UK2Node_FunctionEntry>())
				{
					OutError = FString::Printf(TEXT("a %s cannot be created from text; existing ones are kept when their #id is in the text%s"), *Class->GetName(),
						Class->IsChildOf<UAnimGraphNode_Base>() ? TEXT(" (use add_anim_node)") : TEXT(""));
					return nullptr;
				}
			}
			else
			{
				OutError = FString::Printf(TEXT("unknown node kind '%s'"), *Kind);
				return nullptr;
			}

			if (!Class->GetDefaultObject<UEdGraphNode>()->CanCreateUnderSpecifiedSchema(Graph->GetSchema()))
			{
				OutError = FString::Printf(TEXT("%s is not allowed in this kind of graph"), *Class->GetName());
				return nullptr;
			}

			UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, Class, NAME_None, RF_Transactional);
			Configure(Node);
			bool bChanged = false;
			OutError = ImportProps(Node, Props, bChanged);
			if (!OutError.IsEmpty())
			{
				Node->MarkAsGarbage();
				return nullptr;
			}
			Graph->AddNode(Node, /*bFromUI=*/false, /*bSelectNewNode=*/false);
			Node->CreateNewGuid();
			Node->AllocateDefaultPins(); // before PostPlacedNewNode, as the editor does: Spawn Actor asserts otherwise
			Node->PostPlacedNewNode();
			Finish(Node);
			FString Types;
			if (Props.IsValid() && Props->TryGetStringField(TEXT("types"), Types))
			{
				OutError = ApplyExtraTypes(Node, Types);
				if (!OutError.IsEmpty()) return nullptr; // the whole edit is undone, this node with it
			}
			// bUserAction: otherwise a stub-like event can be greyed out again later (see HandleAddNode's OverrideEvent note).
			if (Node->IsA<UK2Node_Event>()) Node->SetEnabledState(ENodeEnabledState::Enabled, /*bUserAction=*/true);
			return Node;
		}

		/** Nodes a graph has at most one of are matched by name, so text written without ids still finds them. */
		UEdGraphNode* FindUnique(const FString& Kind, const FString& Target, const TSet<UEdGraphNode*>& Taken) const
		{
			if (Kind != TEXT("Entry") && Kind != TEXT("Return") && Kind != TEXT("CustomEvent") && Kind != TEXT("Event")) return nullptr;
			const UFunction* Function = Kind == TEXT("Event") ? FindOverridable(BP, Target) : nullptr;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node || Taken.Contains(Node)) continue;
				const FKind K = DescribeKind(BP, Node);
				if (K.Kind != Kind) continue;
				if (Kind == TEXT("Entry") || Kind == TEXT("Return")) return Node;
				if (Kind == TEXT("CustomEvent") && K.Target.Equals(Target, ESearchCase::IgnoreCase)) return Node;
				if (Function && Function->GetName() == K.Target) return Node;
			}
			return nullptr;
		}

		bool SameTarget(const FKind& K, const FString& Kind, const FString& Target) const
		{
			if (K.Kind != Kind) return false;
			if (Kind == TEXT("Comment") || K.Target.Equals(Target, ESearchCase::IgnoreCase)) return true;
			FString Ignored;
			if (Kind == TEXT("Call"))
			{
				const UFunction* A = FindFunction(BP, K.Target, Ignored);
				return A && A == FindFunction(BP, Target, Ignored);
			}
			if (Kind == TEXT("Event")) // "BeginPlay" for ReceiveBeginPlay
			{
				const UFunction* Function = FindOverridable(BP, Target);
				return Function && Function->GetName() == K.Target;
			}
			return Kind == TEXT("Node") && (TEXT("K2Node_") + Target).Equals(K.Target, ESearchCase::IgnoreCase);
		}
	};

	/** New nodes without a position: execution flows left to right, and data nodes sit under the node they feed. */
	void Layout(UEdGraph* Graph, const TArray<UEdGraphNode*>& New)
	{
		if (New.Num() == 0) return;
		constexpr int32 Column = 440, Row = 220;
		const TSet<UEdGraphNode*> Set(New);
		TArray<FIntRect> Used;
		TSet<UEdGraphNode*> Placed;
		int32 Bottom = 0;
		// A node's real size is only known once it is drawn, so estimate it from its pins.
		auto RectAt = [](const UEdGraphNode* N, int32 X, int32 Y)
		{
			int32 In = 0, Out = 0;
			for (const UEdGraphPin* P : N->Pins)
			{
				if (P && !P->bHidden) ++(P->Direction == EGPD_Input ? In : Out);
			}
			const int32 Above = N->NodeComment.IsEmpty() && !N->IsAutomaticallyPlacedGhostNode() ? 0 : 70; // its comment bubble
			return FIntRect(X, Y - Above, X + 300, Y + 70 + 28 * FMath::Max(In, Out));
		};
		for (UEdGraphNode* N : Graph->Nodes)
		{
			if (N && !Set.Contains(N) && !N->IsA<UEdGraphNode_Comment>()) // a comment box is meant to have nodes in it
			{
				Used.Add(RectAt(N, N->NodePosX, N->NodePosY));
				Bottom = FMath::Max(Bottom, N->NodePosY + Row * 2);
			}
		}
		auto Place = [&](UEdGraphNode* N, int32 X, int32 Y)
		{
			FIntRect Rect = RectAt(N, X, Y);
			while (const FIntRect* Hit = Used.FindByPredicate([&Rect](const FIntRect& U) { return U.Intersect(Rect); }))
			{
				Y += Hit->Max.Y - Rect.Min.Y + 16; // always downwards, so this ends
				Rect = RectAt(N, X, Y);
			}
			Used.Add(Rect);
			N->NodePosX = X;
			N->NodePosY = Y;
			Placed.Add(N);
		};
		// Breadth first from each start node, so a loop back cannot recurse; the first predecessor places a node.
		auto Follow = [&](UEdGraphNode* Start)
		{
			TArray<UEdGraphNode*> Queue = { Start };
			for (int32 i = 0; i < Queue.Num(); ++i)
			{
				UEdGraphNode* N = Queue[i];
				int32 Arm = 0;
				for (const UEdGraphPin* Pin : N->Pins)
				{
					if (!Pin || Pin->Direction != EGPD_Output || !IsExec(Pin)) continue;
					for (const UEdGraphPin* To : Pin->LinkedTo)
					{
						UEdGraphNode* Next = To->GetOwningNode();
						if (Set.Contains(Next) && !Placed.Contains(Next))
						{
							Place(Next, N->NodePosX + Column, N->NodePosY + Arm * Row);
							Queue.Add(Next);
						}
					}
					++Arm;
				}
			}
		};
		for (UEdGraphNode* N : Graph->Nodes)
		{
			if (N && !Set.Contains(N)) Follow(N);
		}
		for (UEdGraphNode* N : New)
		{
			bool bExec = false, bEntered = false;
			for (const UEdGraphPin* P : N->Pins)
			{
				if (P && !P->bHidden && IsExec(P))
				{
					bExec = true;
					bEntered |= P->Direction == EGPD_Input && P->LinkedTo.Num() > 0;
				}
			}
			if (!Placed.Contains(N) && bExec && !bEntered)
			{
				Place(N, 0, Bottom);
				Follow(N);
				for (const UEdGraphNode* P : Placed) Bottom = FMath::Max(Bottom, P->NodePosY + Row * 2);
			}
		}
		// Data nodes, repeated so a chain of them lines up leftwards from its consumer.
		for (bool bProgress = true; bProgress;)
		{
			bProgress = false;
			for (UEdGraphNode* N : New)
			{
				if (Placed.Contains(N)) continue;
				for (const UEdGraphPin* Pin : N->Pins)
				{
					if (!Pin || Pin->Direction != EGPD_Output || Pin->LinkedTo.Num() == 0) continue;
					const UEdGraphNode* User = Pin->LinkedTo[0]->GetOwningNode();
					if (!Set.Contains(User) || Placed.Contains(User))
					{
						Place(N, User->NodePosX - Column * 3 / 4, User->NodePosY + Row);
						bProgress = true;
						break;
					}
				}
			}
		}
		for (UEdGraphNode* N : New)
		{
			if (!Placed.Contains(N)) Place(N, 0, Bottom);
		}
	}

	void Compile(UBlueprint* BP, TArray<FString>& Errors, TArray<FString>& Warnings)
	{
		FCompilerResultsLog Log;
		Log.bSilentMode = true;
		const EBlueprintCompileOptions Options = EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection
			| EBlueprintCompileOptions::SkipFiBSearchMetaUpdate;
#if PLATFORM_WINDOWS
		if (TryCompileBlueprintLogSEH(BP, Options, &Log) != 0) Errors.Add(TEXT("the Blueprint compiler crashed (caught)"));
#else
		FKismetEditorUtilities::CompileBlueprint(BP, Options, &Log);
#endif
		for (const TSharedRef<FTokenizedMessage>& Message : Log.Messages)
		{
			if (Message->GetSeverity() == EMessageSeverity::Error) Errors.AddUnique(Message->ToText().ToString());
			else if (Message->GetSeverity() == EMessageSeverity::Warning) Warnings.AddUnique(Message->ToText().ToString());
		}
		if (BP->Status == BS_Error && Errors.Num() == 0) Errors.Add(TEXT("the Blueprint does not compile"));
	}

	TArray<TSharedPtr<FJsonValue>> StringsJson(const TArray<FString>& In)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FString& S : In) Out.Add(MakeShared<FJsonValueString>(S));
		return Out;
	}

	UEdGraph* FindGraph(const UBlueprint* BP, const FString& Name, FString& OutError)
	{
		TArray<UEdGraph*> Graphs;
		BP->GetAllGraphs(Graphs);
		TArray<FString> Names;
		for (UEdGraph* Graph : Graphs)
		{
			if (!Graph) continue;
			if (Graph->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				if (Cast<UEdGraphSchema_K2>(Graph->GetSchema())) return Graph;
				OutError = FString::Printf(TEXT("Graph '%s' is a %s graph, not a Blueprint node graph"), *Name, *Graph->GetSchema()->GetClass()->GetName());
				return nullptr;
			}
			Names.Add(Graph->GetName());
		}
		OutError = FString::Printf(TEXT("Graph '%s' not found. Graphs: %s"), *Name, *FString::Join(Names, TEXT(", ")));
		return nullptr;
	}

	struct FWire
	{
		TSharedPtr<FJsonObject> Spec;
		FString From, FromPin, To, ToPin, Why;
		bool bDone = false;
	};

	struct FValue
	{
		TSharedPtr<FJsonObject> Spec;
		FString Ref, Pin, Value, Why, Stored;
		bool bDone = false;
	};
}

// ============================================================
// HandleGetGraphSpec — every node, value and wire of one graph
// ============================================================

FString FBlueprintMCPServer::HandleGetGraphSpec(const TMap<FString, FString>& Params)
{
	const FString* Name = Params.Find(TEXT("blueprint"));
	const FString* GraphName = Params.Find(TEXT("graph"));
	if (!Name || Name->IsEmpty() || !GraphName || GraphName->IsEmpty())
	{
		return MakeErrorJson(TEXT("Missing 'blueprint' or 'graph' parameter"));
	}
	FString Error;
	UBlueprint* BP = LoadBlueprintByName(*Name, Error);
	UEdGraph* Graph = BP ? BPMCPGraphText::FindGraph(BP, UrlDecode(*GraphName), Error) : nullptr;
	if (!Graph)
	{
		return MakeErrorJson(Error);
	}
	const FString* Pins = Params.Find(TEXT("pins"));
	return JsonToString(BPMCPGraphText::DescribeGraph(BP, Graph, Pins && *Pins == TEXT("true")));
}

// ============================================================
// HandleApplyGraphSpec — make a graph match a spec, or change nothing
// ============================================================

FString FBlueprintMCPServer::HandleApplyGraphSpec(const FString& Body)
{
	using namespace BPMCPGraphText;

	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid())
	{
		return MakeErrorJson(TEXT("Invalid JSON body"));
	}
	FString BlueprintName, GraphName, Mode = TEXT("patch"), Error;
	bool bDryRun = false;
	Json->TryGetStringField(TEXT("blueprint"), BlueprintName);
	Json->TryGetStringField(TEXT("graph"), GraphName);
	Json->TryGetStringField(TEXT("mode"), Mode);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	if (BlueprintName.IsEmpty() || GraphName.IsEmpty())
	{
		return MakeErrorJson(TEXT("Missing required fields: blueprint, graph"));
	}
	if (Mode != TEXT("patch") && Mode != TEXT("replace"))
	{
		return MakeErrorJson(TEXT("mode must be 'patch' or 'replace'"));
	}

	FEdit Edit;
	Edit.BP = LoadBlueprintByName(BlueprintName, Error);
	Edit.Graph = Edit.BP ? FindGraph(Edit.BP, GraphName, Error) : nullptr;
	Edit.bReplace = Mode == TEXT("replace");
	if (!Edit.Graph)
	{
		return MakeErrorJson(Error);
	}
	UBlueprint* BP = Edit.BP;
	UEdGraph* Graph = Edit.Graph;

	const TArray<TSharedPtr<FJsonValue>> Empty;
	const TArray<TSharedPtr<FJsonValue>>* NodeSpecs = &Empty;
	const TArray<TSharedPtr<FJsonValue>>* WireSpecs = &Empty;
	const TArray<TSharedPtr<FJsonValue>>* DeleteSpecs = &Empty;
	Json->TryGetArrayField(TEXT("nodes"), NodeSpecs);
	Json->TryGetArrayField(TEXT("wires"), WireSpecs);
	Json->TryGetArrayField(TEXT("deletes"), DeleteSpecs);
	if (NodeSpecs->Num() == 0 && DeleteSpecs->Num() == 0)
	{
		// An empty "replace" would wipe the graph; that is far more likely to be a mistake than a request.
		return MakeErrorJson(TEXT("Nothing to write: the text has no nodes"));
	}

	// Rolling back is an editor undo, so there has to be an undo buffer that is ours alone for the duration.
	// CLAUDE-NOTE: a commandlet has no undo buffer (only a full editor's Init makes one). It gets one for this call
	// only: leaving it in place would make every other endpoint start recording transactions headlessly.
	const bool bTemporaryUndo = GEditor && !GEditor->Trans && IsRunningCommandlet();
	if (bTemporaryUndo)
	{
		GEditor->Trans = GEditor->CreateTrans();
	}
	ON_SCOPE_EXIT
	{
		if (bTemporaryUndo)
		{
			GEditor->Trans->Reset(FText::FromString(TEXT("Write graph text finished")));
			GEditor->Trans = nullptr;
		}
	};
	if (!GEditor || !GEditor->Trans)
	{
		return MakeErrorJson(TEXT("The editor's undo system is not available, so a failed write could not be rolled back"));
	}
	if (GEditor->IsTransactionActive())
	{
		return MakeErrorJson(TEXT("An undo transaction is open (begin_transaction?). Call end_transaction first"));
	}
	if (GEditor->PlayWorld)
	{
		return MakeErrorJson(TEXT("Play-in-editor is running. Stop it first"));
	}

	// What the Blueprint's own errors were, so an already broken one can still be worked on.
	TArray<FString> ErrorsBefore, Ignored;
	const bool bWasDirty = BP->GetPackage()->IsDirty();
	if (BP->Status != BS_UpToDate && BP->Status != BS_UpToDateWithWarnings)
	{
		Compile(BP, ErrorsBefore, Ignored);
	}
	const FString Before = Fingerprint(BP, Graph);

	const UEdGraphSchema_K2* Schema = CastChecked<UEdGraphSchema_K2>(Graph->GetSchema());
	const FGuid PreviousTransaction = GEditor->Trans->GetUndoContext(false).TransactionId;
	GEditor->BeginTransaction(FText::FromString(TEXT("Write graph text")));
	Graph->Modify();
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (Node) Node->Modify();
	}

	// ---------------- nodes ----------------
	TMap<FString, UEdGraphNode*> Refs;
	TSet<UEdGraphNode*> Known;
	TArray<UEdGraphNode*> NeedLayout;
	TArray<FValue> Values;
	TArray<FString> Deleted, Inserted;
	TArray<TPair<TSharedPtr<FJsonObject>, UEdGraphNode*>> Items;
	int32 CreatedCount = 0;

	// Ids first: a node named by id must not be claimed by an earlier line that matches by name.
	for (const TSharedPtr<FJsonValue>& V : *NodeSpecs)
	{
		const TSharedPtr<FJsonObject> Spec = V->AsObject();
		if (!Spec.IsValid())
		{
			Edit.Fail(nullptr, TEXT("a node entry is not an object"));
			continue;
		}
		FString Id, Why;
		UEdGraphNode* Node = nullptr;
		if (Spec->TryGetStringField(TEXT("id"), Id) && !Id.IsEmpty())
		{
			Node = Edit.FindById(Id, Why);
			if (!Node)
			{
				Edit.Fail(Spec, Why);
				continue;
			}
			if (Known.Contains(Node))
			{
				Edit.Fail(Spec, FString::Printf(TEXT("node #%s is in the text twice"), *Id));
				continue;
			}
			Known.Add(Node);
		}
		Items.Emplace(Spec, Node);
	}

	for (auto& Item : Items)
	{
		const TSharedPtr<FJsonObject>& Spec = Item.Key;
		UEdGraphNode* Node = Item.Value;
		FString Ref, Kind, Target, Why;
		Spec->TryGetStringField(TEXT("ref"), Ref);
		Spec->TryGetStringField(TEXT("kind"), Kind);
		Spec->TryGetStringField(TEXT("target"), Target);
		if (Ref.IsEmpty() || Refs.Contains(Ref))
		{
			Edit.Fail(Spec, Ref.IsEmpty() ? FString(TEXT("a node has no name")) : FString::Printf(TEXT("the name '%s' is used twice"), *Ref));
			continue;
		}
		if (Node && Kind.IsEmpty())
		{
			Refs.Add(Ref, Node); // "door = #id": a handle on an existing node, nothing about it changes
			continue;
		}
		if (!Node)
		{
			Node = Edit.FindUnique(Kind, Target, Known);
			if (Node)
			{
				Known.Add(Node);
				if (Node->IsAutomaticallyPlacedGhostNode())
				{
					Node->SetEnabledState(ENodeEnabledState::Enabled, /*bUserAction=*/true);
					Node->NodeComment.Empty();
					Node->bCommentBubbleVisible = false;
				}
			}
		}
		const bool bNew = !Node;
		if (bNew)
		{
			Node = Edit.Create(Kind, Target, Spec, Why);
			if (!Node)
			{
				Edit.Fail(Spec, Why);
				continue;
			}
			Known.Add(Node);
			++CreatedCount;
			if (!Spec->HasField(TEXT("x"))) NeedLayout.Add(Node);
		}
		else
		{
			const FKind Current = DescribeKind(BP, Node);
			if (!Edit.SameTarget(Current, Kind, Target))
			{
				Edit.Fail(Spec, FString::Printf(TEXT("this node is '%s %s', not '%s %s'. A node cannot become another kind: leave out its #id to make a new one"),
					*Current.Kind, *Current.Target, *Kind, *Target));
				continue;
			}
			const TArray<TSharedPtr<FJsonValue>>* Params = nullptr;
			if (Kind == TEXT("CustomEvent") && (Spec->TryGetArrayField(TEXT("params"), Params) || Edit.bReplace))
			{
				auto Flat = [](const TArray<TSharedPtr<FJsonValue>>& In)
				{
					FString Out;
					for (const TSharedPtr<FJsonValue>& V : In)
					{
						FEdGraphPinType Type;
						const FString Label = V->AsObject()->GetStringField(TEXT("type"));
						Out += V->AsObject()->GetStringField(TEXT("name")) + TEXT(":") + (ParseType(Label, Type) ? TypeLabel(Type) : Label) + TEXT(";");
					}
					return Out;
				};
				if (Flat(Params ? *Params : Empty) != Flat(ParamsJson(Node)))
				{
					Edit.Fail(Spec, FString::Printf(TEXT("the inputs of existing event '%s' cannot be changed from text; use add_function_parameter / remove_function_parameter"), *Target));
					continue;
				}
			}
			const TSharedPtr<FJsonObject>* Props = nullptr;
			bool bPropsChanged = false;
			if (Spec->TryGetObjectField(TEXT("props"), Props)) Why = ImportProps(Node, *Props, bPropsChanged);
			if (!Why.IsEmpty())
			{
				Edit.Fail(Spec, Why);
				continue;
			}
			if (bPropsChanged) Schema->ReconstructNode(*Node);
			if (Kind == TEXT("Comment")) Node->NodeComment = Target;
		}
		Refs.Add(Ref, Node);

		double Number = 0;
		if (Spec->TryGetNumberField(TEXT("x"), Number)) Node->NodePosX = (int32)Number;
		if (Spec->TryGetNumberField(TEXT("y"), Number)) Node->NodePosY = (int32)Number;
		if (Spec->TryGetNumberField(TEXT("w"), Number)) Node->NodeWidth = (int32)Number;
		if (Spec->TryGetNumberField(TEXT("h"), Number)) Node->NodeHeight = (int32)Number;
		FString Note, State;
		if (Kind != TEXT("Comment") && (Spec->TryGetStringField(TEXT("note"), Note) || Edit.bReplace) && Node->NodeComment != Note)
		{
			Node->NodeComment = Note;
			Node->bCommentBubbleVisible = !Note.IsEmpty();
		}
		if (!Spec->TryGetStringField(TEXT("state"), State) && Edit.bReplace) State = TEXT("enabled");
		if (!State.IsEmpty() && State != StateLabel(Node))
		{
			Node->SetEnabledState(State == TEXT("disabled") ? ENodeEnabledState::Disabled
				: State == TEXT("devonly") ? ENodeEnabledState::DevelopmentOnly : ENodeEnabledState::Enabled, /*bUserAction=*/true);
		}

		const TSharedPtr<FJsonObject>* ValuesObject = nullptr;
		TSet<FString> Mentioned;
		if (Spec->TryGetObjectField(TEXT("values"), ValuesObject))
		{
			for (const auto& Pair : (*ValuesObject)->Values)
			{
				FValue& Value = Values.AddDefaulted_GetRef();
				Value.Spec = Spec;
				Value.Ref = Ref;
				Value.Pin = FString(*Pair.Key);
				Value.Value = Pair.Value->AsString();
				Mentioned.Add(Value.Pin.ToLower());
			}
		}
		if (Edit.bReplace && !bNew)
		{
			// The text is the whole truth in this mode, so a value it no longer mentions goes back to the default.
			for (UEdGraphPin* Pin : TArray<UEdGraphPin*>(Node->Pins))
			{
				if (HasOwnValue(Pin) && !Mentioned.Contains(PinLabel(Pin).ToLower()) && !Mentioned.Contains(Pin->PinName.ToString().ToLower()))
				{
					Schema->ResetPinToAutogeneratedDefaultValue(Pin, /*bCallModifyCallbacks=*/false);
				}
			}
		}
	}

	// ---------------- deletions ----------------
	TArray<UEdGraphNode*> ToDelete;
	for (const TSharedPtr<FJsonValue>& V : *DeleteSpecs)
	{
		const TSharedPtr<FJsonObject> Spec = V->AsObject();
		FString Id, Why;
		if (!Spec.IsValid() || !Spec->TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
		{
			Edit.Fail(Spec, TEXT("delete needs a node #id"));
			continue;
		}
		UEdGraphNode* Node = Edit.FindById(Id, Why);
		if (!Node) Edit.Fail(Spec, Why);
		else if (Known.Contains(Node)) Edit.Fail(Spec, FString::Printf(TEXT("node #%s is both deleted and used in the text"), *Id));
		else if (!Node->CanUserDeleteNode()) Edit.Fail(Spec, FString::Printf(TEXT("'%s' cannot be deleted"), *NodeTitle(Node)));
		else ToDelete.AddUnique(Node);
	}
	if (Edit.bReplace)
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node && !Known.Contains(Node) && !Node->IsAutomaticallyPlacedGhostNode() && Node->CanUserDeleteNode()) ToDelete.AddUnique(Node);
		}
	}

	TArray<FWire> Wires;
	for (const TSharedPtr<FJsonValue>& V : *WireSpecs)
	{
		const TSharedPtr<FJsonObject> Spec = V->AsObject();
		if (!Spec.IsValid())
		{
			Edit.Fail(nullptr, TEXT("a wire entry is not an object"));
			continue;
		}
		FWire& Wire = Wires.AddDefaulted_GetRef();
		Wire.Spec = Spec;
		Spec->TryGetStringField(TEXT("from"), Wire.From);
		Spec->TryGetStringField(TEXT("fromPin"), Wire.FromPin);
		Spec->TryGetStringField(TEXT("to"), Wire.To);
		Spec->TryGetStringField(TEXT("toPin"), Wire.ToPin);
	}

	// Only wire things up when every node exists; otherwise one bad node buries its own error under twenty others.
	if (Edit.Problems.Num() == 0)
	{
		for (const FWire& Wire : Wires)
		{
			for (const FString& Ref : { Wire.From, Wire.To })
			{
				if (!Refs.Contains(Ref)) Edit.Fail(Wire.Spec, FString::Printf(TEXT("nothing in the text is called '%s'"), *Ref));
			}
		}
	}
	if (Edit.Problems.Num() == 0)
	{
		for (UEdGraphNode* Node : ToDelete)
		{
			Deleted.Add(NodeTitle(Node));
			FBlueprintEditorUtils::RemoveNode(BP, Node, /*bDontRecompile=*/true);
		}

		if (Edit.bReplace)
		{
			TSet<TPair<UEdGraphPin*, UEdGraphPin*>> Wanted;
			for (const FWire& Wire : Wires)
			{
				Wanted.Add(TPair<UEdGraphPin*, UEdGraphPin*>(FindVisiblePin(Refs[Wire.From], Wire.FromPin, EGPD_Output), FindVisiblePin(Refs[Wire.To], Wire.ToPin, EGPD_Input)));
			}
			TArray<TPair<UEdGraphPin*, UEdGraphPin*>> Unwanted;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node || Node->IsAutomaticallyPlacedGhostNode()) continue;
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin || Pin->Direction != EGPD_Output || Pin->bHidden) continue;
					for (UEdGraphPin* To : Pin->LinkedTo)
					{
						if (To->bHidden) continue;
						const TPair<UEdGraphPin*, UEdGraphPin*> Link(Pin, To);
						if (!Wanted.Contains(Link)) Unwanted.Add(Link);
					}
				}
			}
			// CLAUDE-NOTE: plain BreakLinkTo, not the schema's version. The schema notifies the nodes, and a node that
			// then rebuilds itself frees the pins still held in this list. Nodes are notified once, afterwards.
			TSet<UEdGraphNode*> Touched;
			for (const auto& Link : Unwanted)
			{
				Touched.Add(Link.Key->GetOwningNode());
				Touched.Add(Link.Value->GetOwningNode());
				Link.Key->BreakLinkTo(Link.Value);
			}
			for (UEdGraphNode* Node : Touched) Node->NodeConnectionListChanged();
		}

		// CLAUDE-NOTE: wires and values run in rounds until nothing more succeeds, because one can create the pins or
		// types another needs: Spawn Actor grows pins from its Class value, and an array node is typed by its first
		// wire. Pins are only split or added (bGrow) once a plain round is stuck.
		bool bGrow = false;
		for (bool bMore = true; bMore;)
		{
			bool bProgress = false;
			// Values first: a Class value can decide the type of an output (Get Components By Class).
			for (FValue& Value : Values)
			{
				if (Value.bDone) continue;
				UEdGraphNode* Node = Refs[Value.Ref];
				UEdGraphPin* Pin = FindOrGrowPin(Node, Value.Pin, EGPD_Input, bGrow);
				Value.Why = Pin ? SetValue(Pin, Value.Value) : FString::Printf(TEXT("no such input. Inputs: %s"), *ListPins(Node, EGPD_Input));
				if (Value.Why.IsEmpty())
				{
					Value.bDone = bProgress = true;
					Pin = FindVisiblePin(Node, Value.Pin, EGPD_Input); // setting a class can rebuild the node
					Value.Stored = Pin ? ValueLabel(Pin) : FString();
				}
			}
			// Arrays, sets and maps first: they decide the item type of an "any type" function, and an item wired first
			// would fix it to its own, narrower class.
			for (const bool bContainers : { true, false })
			for (FWire& Wire : Wires)
			{
				if (Wire.bDone) continue;
				UEdGraphNode* FromNode = Refs[Wire.From];
				UEdGraphNode* ToNode = Refs[Wire.To];
				UEdGraphPin* From = FindOrGrowPin(FromNode, Wire.FromPin, EGPD_Output, bGrow);
				UEdGraphPin* To = FindOrGrowPin(ToNode, Wire.ToPin, EGPD_Input, bGrow);
				// Growing one end can rebuild the node, and both ends may be the same node.
				if (bGrow) From = FindVisiblePin(FromNode, Wire.FromPin, EGPD_Output);
				if (!From || !To)
				{
					Wire.Why = !From
						? FString::Printf(TEXT("%s has no output '%s'. Outputs: %s"), *Wire.From, Wire.FromPin.IsEmpty() ? TEXT("(execution)") : *Wire.FromPin, *ListPins(FromNode, EGPD_Output))
						: FString::Printf(TEXT("%s has no input '%s'. Inputs: %s"), *Wire.To, Wire.ToPin.IsEmpty() ? TEXT("(execution)") : *Wire.ToPin, *ListPins(ToNode, EGPD_Input));
					continue;
				}
				if (bContainers && !From->PinType.IsContainer()) continue;
				if (From->LinkedTo.Contains(To))
				{
					Wire.bDone = bProgress = true;
					continue;
				}
				const FPinConnectionResponse Response = Schema->CanCreateConnection(From, To);
				if (Response.Response == CONNECT_RESPONSE_DISALLOW)
				{
					Wire.Why = FString::Printf(TEXT("cannot wire %s.%s (%s) to %s.%s (%s): %s"), *Wire.From, *PinLabel(From), *TypeLabel(From->PinType),
						*Wire.To, *PinLabel(To), *TypeLabel(To->PinType), *Response.Message.ToString());
					continue;
				}
				if (Schema->TryCreateConnection(From, To)) Wire.bDone = bProgress = true;
				else Wire.Why = FString::Printf(TEXT("the editor refused the wire %s.%s -> %s.%s"), *Wire.From, *Wire.FromPin, *Wire.To, *Wire.ToPin);
			}
			if (!bProgress)
			{
				bMore = !bGrow;
				bGrow = true;
			}
		}

		// Measured, not assumed: a later wire can displace an earlier one, and rebuilding a node can drop a value.
		TSet<UEdGraphNode*> Auto;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node && !Known.Contains(Node) && !Before.Contains(Node->NodeGuid.ToString()))
			{
				Auto.Add(Node);
				NeedLayout.Add(Node);
				Inserted.Add(NodeTitle(Node));
			}
		}
		for (const FWire& Wire : Wires)
		{
			if (!Wire.bDone)
			{
				Edit.Fail(Wire.Spec, Wire.Why);
				continue;
			}
			const UEdGraphPin* From = FindVisiblePin(Refs[Wire.From], Wire.FromPin, EGPD_Output);
			const UEdGraphPin* To = FindVisiblePin(Refs[Wire.To], Wire.ToPin, EGPD_Input);
			bool bLinked = false;
			if (From && To)
			{
				bLinked = From->LinkedTo.Contains(To);
				for (const UEdGraphPin* P : To->LinkedTo) // through a conversion node the editor put in between
				{
					bLinked |= Auto.Contains(P->GetOwningNode()) && From->LinkedTo.ContainsByPredicate(
						[P](const UEdGraphPin* Q) { return Q->GetOwningNode() == P->GetOwningNode(); });
				}
			}
			if (!bLinked)
			{
				Edit.Fail(Wire.Spec, FString::Printf(TEXT("the wire %s.%s -> %s.%s was pushed out by another wire: an execution output and a data input each take only one"),
					*Wire.From, *Wire.FromPin, *Wire.To, *Wire.ToPin));
			}
		}
		for (const FValue& Value : Values)
		{
			const UEdGraphPin* Pin = FindVisiblePin(Refs[Value.Ref], Value.Pin, EGPD_Input);
			if (!Value.bDone) Edit.Fail(Value.Spec, FString::Printf(TEXT("%s(%s=...): %s"), *Value.Ref, *Value.Pin, *Value.Why));
			else if (!Pin || Pin->LinkedTo.Num() || !SameValue(Pin, Value.Stored))
			{
				Edit.Fail(Value.Spec, FString::Printf(TEXT("%s(%s=...): the value did not stay set"), *Value.Ref, *Value.Pin));
			}
		}
		Layout(Graph, NeedLayout);
	}

	GEditor->EndTransaction();

	// ---------------- keep or undo ----------------
	const bool bChanged = Edit.Problems.Num() > 0 || Fingerprint(BP, Graph) != Before;
	TArray<FString> Errors, Warnings;
	// CLAUDE-NOTE: compile AFTER the transaction has closed. Compiling a Widget Blueprint inside one keeps its old
	// classes alive in the undo buffer and ends in a fatal "World Leak" (see ExecuteEndpoint), which is also why
	// this endpoint is not in MutationEndpoints.
	if (bChanged && Edit.Problems.Num() == 0)
	{
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
		Compile(BP, Errors, Warnings);
	}
	const bool bOk = Edit.Problems.Num() == 0 && Errors.Num() <= ErrorsBefore.Num();

	// Ids of what was written, taken before any undo removes the nodes.
	TSharedRef<FJsonObject> Ids = MakeShared<FJsonObject>();
	for (const auto& Pair : Refs) Ids->SetStringField(Pair.Key, Pair.Value->NodeGuid.ToString());

	bool bRestored = true, bSaved = false;
	if (!bOk || bDryRun || !bChanged)
	{
		// Guard: if our transaction recorded nothing it is not on the stack, and undoing would revert the user's own last edit.
		if (GEditor->Trans->GetUndoContext(false).TransactionId != PreviousTransaction)
		{
			bRestored = GEditor->UndoTransaction(/*bCanRedo=*/false);
		}
		if (bChanged)
		{
			TArray<FString> RestoreErrors;
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			Compile(BP, RestoreErrors, Ignored);
			bRestored = bRestored && RestoreErrors.Num() <= ErrorsBefore.Num();
		}
		const FString After = Fingerprint(BP, Graph);
		if (After != Before)
		{
			bRestored = false;
			TArray<FString> A, B;
			Before.ParseIntoArrayLines(A);
			After.ParseIntoArrayLines(B);
			for (const FString& Line : A) if (!B.Contains(Line)) UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP: graph text undo lost: %s"), *Line);
			for (const FString& Line : B) if (!A.Contains(Line)) UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP: graph text undo left: %s"), *Line);
		}
		if (bRestored && !bWasDirty) BP->GetPackage()->SetDirtyFlag(false);
	}
	else
	{
		Graph->NotifyGraphChanged();
		bSaved = SaveBlueprintPackage(BP);
	}

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: ApplyGraphSpec '%s' in '%s' (%s%s): %s, %d created, %d deleted, %d problems, %d compile errors"),
		*Graph->GetName(), *BlueprintName, *Mode, bDryRun ? TEXT(", dry run") : TEXT(""), bOk ? TEXT("ok") : TEXT("rolled back"),
		CreatedCount, Deleted.Num(), Edit.Problems.Num(), Errors.Num());

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), bOk && bRestored && (bDryRun || !bChanged || bSaved));
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("changed"), bChanged);
	Result->SetBoolField(TEXT("applied"), bOk && bChanged && !bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetBoolField(TEXT("restored"), bRestored);
	Result->SetStringField(TEXT("blueprint"), BP->GetPathName());
	Result->SetStringField(TEXT("graph"), Graph->GetName());
	Result->SetNumberField(TEXT("created"), CreatedCount);
	Result->SetNumberField(TEXT("wires"), Wires.Num());
	Result->SetArrayField(TEXT("deleted"), StringsJson(Deleted));
	Result->SetArrayField(TEXT("inserted"), StringsJson(Inserted));
	Result->SetArrayField(TEXT("problems"), Edit.Problems);
	Result->SetArrayField(TEXT("compileErrors"), StringsJson(Errors));
	Result->SetArrayField(TEXT("compileWarnings"), StringsJson(Warnings));
	Result->SetNumberField(TEXT("compileErrorsBefore"), ErrorsBefore.Num());
	if (bOk && !bDryRun) Result->SetObjectField(TEXT("ids"), Ids);
	return JsonToString(Result);
}
