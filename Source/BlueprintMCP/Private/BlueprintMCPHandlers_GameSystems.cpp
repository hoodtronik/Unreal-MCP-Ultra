#include "BlueprintMCPServer.h"
#include "BlueprintMCPAssetEdit.h"
#include "BlueprintMCPPropertyText.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameplayTagsEditorModule.h"
#include "GameplayTagsManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/DataValidation.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/FieldPath.h"

// ============================================================
// Gameplay tags, and gameplay effects of the Gameplay Ability System.
//
// CLAUDE-NOTE (2026-12-10): the effects are edited through reflection only, with no link to the GameplayAbilities
// plugin: most projects have it off, and a plugin that links it would switch it on for all of them. Where it is off the
// endpoints say so.
// ============================================================

namespace BPMCPGameSystems
{
	using namespace BPMCPPropertyText;
	using namespace BPMCPAssetEdit;

	// ---------- Gameplay tags ----------

	TSharedRef<FJsonObject> DescribeTag(const FName Tag)
	{
		FString Comment;
		TArray<FName> Sources;
		bool bExplicit = false, bRestricted = false, bAllowChildren = false;
		UGameplayTagsManager::Get().GetTagEditorData(Tag, Comment, Sources, bExplicit, bRestricted, bAllowChildren);
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("tag"), Tag.ToString());
		Out->SetBoolField(TEXT("explicit"), bExplicit);
		if (!Comment.IsEmpty()) Out->SetStringField(TEXT("comment"), Comment);
		TArray<FString> Names;
		for (const FName& Source : Sources) Names.Add(Source.ToString());
		Out->SetStringField(TEXT("source"), FString::Join(Names, TEXT(", ")));
		return Out;
	}

	// ---------- Gameplay effects ----------

	UClass* GasClass(const TCHAR* Name)
	{
		return FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/GameplayAbilities.%s"), Name));
	}

	const TCHAR* GasOff = TEXT("The Gameplay Abilities plugin is not enabled in this project. Enable it (Edit > Plugins > Gameplay Abilities) and restart the editor");

	/** The value at "A.B.C" inside a struct, as text. */
	FString Nested(const UStruct* Struct, const void* Ptr, const TCHAR* Path)
	{
		TArray<FString> Parts;
		FString(Path).ParseIntoArray(Parts, TEXT("."));
		const FProperty* Prop = nullptr;
		for (int32 i = 0; i < Parts.Num(); ++i)
		{
			Prop = Struct->FindPropertyByName(FName(*Parts[i]));
			if (!Prop) return FString();
			Ptr = Prop->ContainerPtrToValuePtr<void>(Ptr);
			const FStructProperty* Inner = CastField<FStructProperty>(Prop);
			if (i + 1 < Parts.Num() && !Inner) return FString();
			if (Inner) Struct = Inner->Struct;
		}
		FString Out;
		Prop->ExportTextItem_Direct(Out, Ptr, nullptr, nullptr, PPF_None);
		return Out;
	}

	/** "HealthSet.Health": an attribute of an attribute set. */
	FProperty* FindAttribute(const FString& Name, FString& Why)
	{
		FString SetName, AttrName;
		const UClass* Base = GasClass(TEXT("AttributeSet"));
		UClass* Set = Name.Split(TEXT("."), &SetName, &AttrName, ESearchCase::IgnoreCase, ESearchDir::FromEnd) ? FindClass(SetName, Base) : nullptr;
		FProperty* Prop = Set ? Set->FindPropertyByName(FName(*AttrName)) : nullptr;
		const FStructProperty* Struct = CastField<FStructProperty>(Prop);
		const UScriptStruct* Data = FindObject<UScriptStruct>(nullptr, TEXT("/Script/GameplayAbilities.GameplayAttributeData"));
		if (Prop && (Prop->IsA<FFloatProperty>() || (Struct && Data && Struct->Struct->IsChildOf(Data)))) return Prop;
		if (!Set) Why = FString::Printf(TEXT("'%s' is not Set.Attribute with an existing attribute set. gameplay_effect(action=\"list\") shows them"), *Name);
		else
		{
			TArray<FString> Has;
			for (TFieldIterator<FProperty> It(Set); It; ++It) if (It->GetOwnerClass() != UObject::StaticClass() && (It->IsA<FFloatProperty>() || It->IsA<FStructProperty>())) Has.Add(It->GetName());
			Why = FString::Printf(TEXT("%s has no attribute '%s'. It has: %s"), *Set->GetName(), *AttrName, *FString::Join(Has, TEXT(", ")));
		}
		return nullptr;
	}

	FArrayProperty* ArrayOf(const UObject* Effect, const TCHAR* Name)
	{
		return FindFProperty<FArrayProperty>(Effect->GetClass(), Name);
	}

	FJsonValues ReadModifiers(const UObject* Effect)
	{
		FJsonValues Out;
		const FArrayProperty* Array = ArrayOf(Effect, TEXT("Modifiers"));
		const FStructProperty* Inner = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (!Inner) return Out;
		FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Effect));
		for (int32 i = 0; i < Helper.Num(); ++i)
		{
			const void* Item = Helper.GetRawPtr(i);
			TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
			// "/Script/Module.Set:Health" -> "Set.Health"
			FString Path = Nested(Inner->Struct, Item, TEXT("Attribute.Attribute")), Module, Rest;
			if (Path.Split(TEXT("."), &Module, &Rest, ESearchCase::IgnoreCase, ESearchDir::FromEnd)) Path = Rest;
			M->SetStringField(TEXT("attribute"), Path.Replace(TEXT(":"), TEXT(".")));
			M->SetStringField(TEXT("op"), Nested(Inner->Struct, Item, TEXT("ModifierOp")));
			if (Nested(Inner->Struct, Item, TEXT("ModifierMagnitude.MagnitudeCalculationType")) == TEXT("ScalableFloat")
				&& Nested(Inner->Struct, Item, TEXT("ModifierMagnitude.ScalableFloatMagnitude.Curve.RowName")) == TEXT("None"))
			{
				M->SetNumberField(TEXT("value"), FCString::Atod(*Nested(Inner->Struct, Item, TEXT("ModifierMagnitude.ScalableFloatMagnitude.Value"))));
			}
			else M->SetStringField(TEXT("magnitude"), Nested(Inner->Struct, Item, TEXT("ModifierMagnitude")));
			Out.Add(MakeShared<FJsonValueObject>(M));
		}
		return Out;
	}

	FJsonValues ReadComponents(const UObject* Effect)
	{
		FJsonValues Out;
		const FArrayProperty* Array = ArrayOf(Effect, TEXT("GEComponents"));
		const FObjectPropertyBase* Inner = Array ? CastField<FObjectPropertyBase>(Array->Inner) : nullptr;
		if (!Inner) return Out;
		FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Effect));
		for (int32 i = 0; i < Helper.Num(); ++i)
		{
			const UObject* Component = Inner->GetObjectPropertyValue(Helper.GetRawPtr(i));
			if (!Component) continue;
			TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
			C->SetStringField(TEXT("class"), ClassLabel(Component->GetClass()));
			C->SetObjectField(TEXT("props"), ExportProps(Component));
			Out.Add(MakeShared<FJsonValueObject>(C));
		}
		return Out;
	}

	void Describe(const UObject* Effect, const UObject* Parent, const TSharedRef<FJsonObject>& Result)
	{
		// What differs from the effect it derives from. (An effect is the class defaults of its Blueprint, so "its own
		// defaults" would be itself.)
		const TSharedRef<FJsonObject> Props = ExportProps(Parent->GetClass(), Effect, Parent, Effect, EScope::Template);
		Props->RemoveField(TEXT("Modifiers"));
		Result->SetObjectField(TEXT("props"), Props);
		Result->SetArrayField(TEXT("modifiers"), ReadModifiers(Effect));
		Result->SetArrayField(TEXT("components"), ReadComponents(Effect));
	}

	/** Change an effect (the class defaults of its Blueprint, or a copy of them to try it out on). */
	void Apply(UObject* Effect, const FJsonObject& Json, FProblems& Problems)
	{
		Effect->Modify();
		const TSharedPtr<FJsonObject>* Props = nullptr;
		if (Json.TryGetObjectField(TEXT("props"), Props))
		{
			const FString Why = ImportProps(Effect, *Props, /*bReplace=*/false);
			if (!Why.IsEmpty()) Problems.Add(0, Why);
		}

		const FJsonValues* Modifiers = nullptr;
		FArrayProperty* Array = ArrayOf(Effect, TEXT("Modifiers"));
		const FStructProperty* Inner = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (Json.TryGetArrayField(TEXT("modifiers"), Modifiers) && Inner)
		{
			FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Effect));
			Helper.EmptyAndAddValues(Modifiers->Num());
			for (int32 i = 0; i < Modifiers->Num(); ++i)
			{
				const TSharedPtr<FJsonObject>* M = nullptr;
				FString Name, Op = TEXT("AddBase"), Magnitude, Why;
				double Value = 0;
				if (!(*Modifiers)[i]->TryGetObject(M) || !(*M)->TryGetStringField(TEXT("attribute"), Name))
				{
					Problems.Add(0, FString::Printf(TEXT("modifier %d: needs an attribute"), i + 1));
					continue;
				}
				(*M)->TryGetStringField(TEXT("op"), Op);
				if (!(*M)->TryGetStringField(TEXT("magnitude"), Magnitude))
				{
					(*M)->TryGetNumberField(TEXT("value"), Value);
					Magnitude = FString::Printf(TEXT("(MagnitudeCalculationType=ScalableFloat,ScalableFloatMagnitude=(Value=%s))"), *FString::SanitizeFloat(Value));
				}
				FProperty* Attribute = FindAttribute(Name, Why);
				void* Item = Helper.GetRawPtr(i);
				const FStructProperty* AttrStruct = CastField<FStructProperty>(Inner->Struct->FindPropertyByName(TEXT("Attribute")));
				const FProperty* OpProp = Inner->Struct->FindPropertyByName(TEXT("ModifierOp"));
				const FProperty* MagProp = Inner->Struct->FindPropertyByName(TEXT("ModifierMagnitude"));
				if (Attribute && AttrStruct && OpProp && MagProp)
				{
					void* Attr = AttrStruct->ContainerPtrToValuePtr<void>(Item);
					if (const FStrProperty* P = FindFProperty<FStrProperty>(AttrStruct->Struct, TEXT("AttributeName"))) P->SetPropertyValue_InContainer(Attr, Attribute->GetName());
					if (const FFieldPathProperty* P = FindFProperty<FFieldPathProperty>(AttrStruct->Struct, TEXT("Attribute"))) P->SetPropertyValue_InContainer(Attr, FFieldPath(Attribute));
					if (const FObjectPropertyBase* P = FindFProperty<FObjectPropertyBase>(AttrStruct->Struct, TEXT("AttributeOwner"))) P->SetObjectPropertyValue_InContainer(Attr, Attribute->GetOwnerStruct());
					if (!OpProp->ImportText_Direct(*Op, OpProp->ContainerPtrToValuePtr<void>(Item), Effect, PPF_None)
						|| Nested(Inner->Struct, Item, TEXT("ModifierOp")) != Op)
					{
						Why = FString::Printf(TEXT("'%s' is not an operation. Use AddBase, MultiplyAdditive, DivideAdditive, MultiplyCompound, AddFinal or Override"), *Op);
					}
					else if (!MagProp->ImportText_Direct(*Magnitude, MagProp->ContainerPtrToValuePtr<void>(Item), Effect, PPF_None)) Why = FString::Printf(TEXT("the magnitude '%s' could not be read"), *Magnitude);
				}
				if (!Why.IsEmpty()) Problems.Add(0, FString::Printf(TEXT("modifier %d: %s"), i + 1, *Why));
			}
		}

		const FJsonValues* Components = nullptr;
		Array = ArrayOf(Effect, TEXT("GEComponents"));
		const FObjectPropertyBase* Slot = Array ? CastField<FObjectPropertyBase>(Array->Inner) : nullptr;
		if (Json.TryGetArrayField(TEXT("components"), Components) && Slot)
		{
			FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Effect));
			for (const TSharedPtr<FJsonValue>& Value : *Components)
			{
				const TSharedPtr<FJsonObject>* C = nullptr;
				FString Label;
				bool bRemove = false;
				if (Value->TryGetObject(C)) (*C)->TryGetStringField(TEXT("class"), Label);
				UClass* Class = Label.IsEmpty() ? nullptr : FindClass(Label, GasClass(TEXT("GameplayEffectComponent")));
				if (!Class || Class->HasAnyClassFlags(CLASS_Abstract))
				{
					Problems.Add(0, FString::Printf(TEXT("'%s' is not a gameplay effect component. gameplay_effect(action=\"list\") shows them"), *Label));
					continue;
				}
				(*C)->TryGetBoolField(TEXT("remove"), bRemove);
				int32 At = INDEX_NONE;
				for (int32 i = 0; i < Helper.Num() && At == INDEX_NONE; ++i)
				{
					const UObject* Have = Slot->GetObjectPropertyValue(Helper.GetRawPtr(i));
					if (Have && Have->GetClass() == Class) At = i;
				}
				if (bRemove)
				{
					if (At != INDEX_NONE) Helper.RemoveValues(At);
					continue;
				}
				if (At == INDEX_NONE)
				{
					At = Helper.AddValue();
					// Like UGameplayEffect::AddComponent: part of the effect, with the flags an effect hands down.
					Slot->SetObjectPropertyValue(Helper.GetRawPtr(At), NewObject<UObject>(Effect, Class, NAME_None, Effect->GetMaskedFlags(RF_PropagateToSubObjects) | RF_Transactional));
				}
				UObject* Component = Slot->GetObjectPropertyValue(Helper.GetRawPtr(At));
				const TSharedPtr<FJsonObject>* ComponentProps = nullptr;
				Component->Modify();
				const FString Why = (*C)->TryGetObjectField(TEXT("props"), ComponentProps) ? ImportProps(Component, *ComponentProps, /*bReplace=*/false) : FString();
				if (!Why.IsEmpty()) Problems.Add(0, FString::Printf(TEXT("%s: %s"), *Label, *Why));
			}
		}
	}

	/** What the effect's own check says. Errors are problems; warnings are only told. */
	TArray<FString> Validate(const UObject* Effect, FProblems* Problems)
	{
		FDataValidationContext Context;
		Effect->IsDataValid(Context);
		TArray<FText> Warnings, Errors;
		Context.SplitIssues(Warnings, Errors);
		if (Problems) for (const FText& Error : Errors) Problems->Add(0, Error.ToString());
		TArray<FString> Out;
		for (const FText& Warning : Warnings) Out.Add(Warning.ToString());
		return Out;
	}
}

// ============================================================
// Handlers
// ============================================================

FString FBlueprintMCPServer::HandleGameplayTags(const FString& Body)
{
	using namespace BPMCPGameSystems;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Action = TEXT("list"), Tag, To, Comment, Source, Filter;
	Json->TryGetStringField(TEXT("action"), Action);
	Json->TryGetStringField(TEXT("tag"), Tag);
	Json->TryGetStringField(TEXT("to"), To);
	Json->TryGetStringField(TEXT("comment"), Comment);
	Json->TryGetStringField(TEXT("source"), Source);
	Json->TryGetStringField(TEXT("filter"), Filter);
	UGameplayTagsManager& Manager = UGameplayTagsManager::Get();
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();

	if (Action == TEXT("list"))
	{
		FGameplayTagContainer All;
		Manager.RequestAllGameplayTags(All, /*OnlyIncludeDictionaryTags=*/false);
		TArray<FName> Names;
		for (const FGameplayTag& Each : All) if (Filter.IsEmpty() || Each.ToString().Contains(Filter)) Names.Add(Each.GetTagName());
		Names.Sort(FNameLexicalLess());
		FJsonValues Rows;
		for (const FName& Name : Names) Rows.Add(MakeShared<FJsonValueObject>(DescribeTag(Name)));
		Result->SetArrayField(TEXT("tags"), Rows);
		return JsonToString(Result);
	}

	if (Tag.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: tag"));
	const FName Name(*Tag);
	FString Why;
	bool bDone = false;
	IGameplayTagsEditorModule& Editor = IGameplayTagsEditorModule::Get();
	// CLAUDE-NOTE: the editor module only reports a failure as a pop-up on screen, so every reason is checked here first.
	if (Action == TEXT("add"))
	{
		FText Error;
		FString Fixed;
		if (!Manager.IsValidGameplayTagString(Tag, &Error, &Fixed)) Why = FString::Printf(TEXT("'%s' is not a valid tag: %s. Try '%s'"), *Tag, *Error.ToString(), *Fixed);
		else if (Manager.IsDictionaryTag(Name)) Result->SetBoolField(TEXT("existed"), true);
		else if (!Editor.AddNewGameplayTagToINI(Tag, Comment, Source.IsEmpty() ? NAME_None : FName(*Source)) || !Manager.IsDictionaryTag(Name))
		{
			Why = FString::Printf(TEXT("'%s' could not be added%s"), *Tag, Source.IsEmpty() ? TEXT("") : TEXT(". Is the source a tag .ini file of this project?"));
		}
		else bDone = true;
	}
	else if (Action == TEXT("remove") || Action == TEXT("rename"))
	{
		FString OldComment;
		TArray<FName> Sources;
		bool bExplicit = false, bRestricted = false, bAllowChildren = false;
		if (!Manager.GetTagEditorData(Name, OldComment, Sources, bExplicit, bRestricted, bAllowChildren)) Why = FString::Printf(TEXT("there is no tag '%s'"), *Tag);
		else if (!bExplicit || Sources.Num() == 0) Why = FString::Printf(TEXT("'%s' only exists because longer tags start with it. Change those instead"), *Tag);
		else if (Action == TEXT("remove"))
		{
			// CLAUDE-NOTE: asked here, because DeleteTagFromINI only refuses a used tag by way of a dialog, and with no
			// dialog (unattended, commandlet) it deletes. Seen live on 5.8: a tag granted by a saved effect was removed.
			// The registry learns what a just-saved asset refers to only when its file watcher comes round, so the
			// files of the loaded project packages are read again first (seen live: the check missed a fresh effect).
			IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			TArray<FString> Files;
			for (TObjectIterator<UPackage> It; It; ++It)
			{
				const FString PackageName = It->GetName();
				FString File;
				if (!PackageName.StartsWith(TEXT("/Engine/")) && !PackageName.StartsWith(TEXT("/Script/")) && !PackageName.StartsWith(TEXT("/Temp/"))
					&& FPackageName::DoesPackageExist(PackageName, &File)) Files.Add(File);
			}
			Registry.ScanModifiedAssetFiles(Files);
			TArray<FAssetIdentifier> Users;
			Registry.GetReferencers(
				FAssetIdentifier(FGameplayTag::StaticStruct(), Name), Users, UE::AssetRegistry::EDependencyCategory::SearchableName);
			TArray<FString> Names;
			for (const FAssetIdentifier& User : Users) if (Names.Num() < 10) Names.Add(User.PackageName.ToString());
			if (Users.Num()) Why = FString::Printf(TEXT("'%s' is still used by %d asset(s): %s. Change those first"), *Tag, Users.Num(), *FString::Join(Names, TEXT(", ")));
			else bDone = Editor.DeleteTagFromINI(Manager.FindTagNode(Name));
			if (!bDone && Why.IsEmpty()) Why = FString::Printf(TEXT("'%s' could not be removed: it is still used by assets, or it is defined in C++ or in another plugin"), *Tag);
		}
		else
		{
			FText Error;
			FString Fixed;
			if (To.IsEmpty()) Why = TEXT("rename needs 'to'");
			else if (!Manager.IsValidGameplayTagString(To, &Error, &Fixed)) Why = FString::Printf(TEXT("'%s' is not a valid tag: %s"), *To, *Error.ToString());
			else if (Manager.IsDictionaryTag(FName(*To))) Why = FString::Printf(TEXT("there already is a tag '%s'"), *To);
			else
			{
				bDone = Editor.RenameTagInINI(Tag, To) && Manager.IsDictionaryTag(FName(*To));
				if (!bDone) Why = FString::Printf(TEXT("'%s' could not be renamed: it is defined in C++ or in another plugin"), *Tag);
			}
		}
	}
	else return MakeErrorJson(FString::Printf(TEXT("Unknown action '%s'. Use list, add, remove or rename"), *Action));

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: gameplay tag %s '%s': %s"), *Action, *Tag, Why.IsEmpty() ? TEXT("ok") : *Why);
	if (!Why.IsEmpty()) return MakeErrorJson(Why);
	Result->SetBoolField(TEXT("success"), true);
	Result->SetBoolField(TEXT("changed"), bDone);
	const FName Now = Action == TEXT("rename") ? FName(*To) : Name;
	if (Action != TEXT("remove")) Result->SetObjectField(TEXT("tag"), DescribeTag(Now));
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleGasInfo(const TMap<FString, FString>& Params)
{
	using namespace BPMCPGameSystems;
	const UClass* EffectClass = GasClass(TEXT("GameplayEffect"));
	if (!EffectClass) return MakeErrorJson(GasOff);
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	auto Blueprints = [&](const TCHAR* Base)
	{
		TSet<FTopLevelAssetPath> Derived;
		Registry.GetDerivedClassNames({ GasClass(Base)->GetClassPathName() }, {}, Derived);
		TArray<FString> Out;
		for (const FTopLevelAssetPath& Class : Derived) if (!Class.GetPackageName().ToString().StartsWith(TEXT("/Script/"))) Out.Add(Class.GetPackageName().ToString());
		Out.Sort();
		return Strings(Out);
	};
	Result->SetArrayField(TEXT("effects"), Blueprints(TEXT("GameplayEffect")));
	Result->SetArrayField(TEXT("abilities"), Blueprints(TEXT("GameplayAbility")));
	FJsonValues Cues = Blueprints(TEXT("GameplayCueNotify_Static"));
	Cues.Append(Blueprints(TEXT("GameplayCueNotify_Actor")));
	Result->SetArrayField(TEXT("cues"), Cues);
	TArray<FString> CueTags;
	const FGameplayTag CueRoot = UGameplayTagsManager::Get().RequestGameplayTag(TEXT("GameplayCue"), /*ErrorIfNotFound=*/false);
	if (CueRoot.IsValid())
	{
		for (const FGameplayTag& Tag : UGameplayTagsManager::Get().RequestGameplayTagChildren(CueRoot)) CueTags.Add(Tag.ToString());
	}
	CueTags.Sort();
	Result->SetArrayField(TEXT("cueTags"), Strings(CueTags));

	const UScriptStruct* Data = FindObject<UScriptStruct>(nullptr, TEXT("/Script/GameplayAbilities.GameplayAttributeData"));
	TArray<UClass*> Classes;
	GetDerivedClasses(GasClass(TEXT("AttributeSet")), Classes);
	Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
	FJsonValues Sets, Components;
	for (const UClass* Class : Classes)
	{
		if (Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_"))) continue;
		TArray<FString> Attributes;
		for (TFieldIterator<FProperty> It(Class); It; ++It)
		{
			const FStructProperty* Struct = CastField<FStructProperty>(*It);
			if (It->IsA<FFloatProperty>() || (Struct && Data && Struct->Struct->IsChildOf(Data))) Attributes.Add(Class->GetName() + TEXT(".") + It->GetName());
		}
		if (Attributes.Num()) Sets.Append(Strings(Attributes));
	}
	Result->SetArrayField(TEXT("attributes"), Sets);
	Classes.Reset();
	GetDerivedClasses(GasClass(TEXT("GameplayEffectComponent")), Classes);
	Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
	for (const UClass* Class : Classes)
	{
		if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated)) continue;
		TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
		C->SetStringField(TEXT("class"), ClassLabel(Class));
		C->SetStringField(TEXT("properties"), ListProps(Class, EScope::Template));
		Components.Add(MakeShared<FJsonValueObject>(C));
	}
	Result->SetArrayField(TEXT("components"), Components);
	Result->SetStringField(TEXT("effectProperties"), ListProps(EffectClass, EScope::Template));
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleGameplayEffect(const FString& Body)
{
	using namespace BPMCPGameSystems;
	UClass* Base = GasClass(TEXT("GameplayEffect"));
	return Base ? EditGasBlueprint(Body, Base, TEXT("Gameplay Effect")) : MakeErrorJson(GasOff);
}

FString FBlueprintMCPServer::HandleGameplayAbility(const FString& Body)
{
	using namespace BPMCPGameSystems;
	UClass* Base = GasClass(TEXT("GameplayAbility"));
	return Base ? EditGasBlueprint(Body, Base, TEXT("Gameplay Ability")) : MakeErrorJson(GasOff);
}

// A cue notify is either a static one (no actor, for one-off effects) or an actor one (spawned, for looping effects).
FString FBlueprintMCPServer::HandleGameplayCue(const FString& Body)
{
	using namespace BPMCPGameSystems;
	UClass* Static = GasClass(TEXT("GameplayCueNotify_Static"));
	UClass* Actor = GasClass(TEXT("GameplayCueNotify_Actor"));
	if (!Static || !Actor) return MakeErrorJson(GasOff);
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, Parent;
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetStringField(TEXT("parent"), Parent);
	UClass* Base = Static;
	if (const UBlueprint* BP = Load<UBlueprint>(Path)) { if (BP->GeneratedClass && BP->GeneratedClass->IsChildOf(Actor)) Base = Actor; }
	else if (!Parent.IsEmpty() && FindClass(Parent, Actor)) Base = Actor;
	return EditGasBlueprint(Body, Base, TEXT("Gameplay Cue Notify"));
}

// Gameplay Effects, Abilities and Cue Notifies are all Blueprints whose class defaults hold everything: one way to edit them.
FString FBlueprintMCPServer::EditGasBlueprint(const FString& Body, UClass* EffectClass, const TCHAR* Kind)
{
	using namespace BPMCPGameSystems;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, ParentName;
	bool bDryRun = false;
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	const bool bWrite = Json->HasField(TEXT("props")) || Json->HasField(TEXT("modifiers")) || Json->HasField(TEXT("components")) || Json->HasField(TEXT("parent"));
	if (bWrite && GEditor && GEditor->PlayWorld) return MakeErrorJson(TEXT("Play-in-editor is running. Stop it first"));

	FProblems Problems;
	const FJsonValues* Tags = nullptr;
	if (Json->TryGetArrayField(TEXT("requireTags"), Tags))
	{
		for (const TSharedPtr<FJsonValue>& Tag : *Tags)
		{
			if (!UGameplayTagsManager::Get().RequestGameplayTag(FName(*Tag->AsString()), /*ErrorIfNotFound=*/false).IsValid())
			{
				Problems.Add(0, FString::Printf(TEXT("there is no gameplay tag '%s'. Add it with gameplay_tags first"), *Tag->AsString()));
			}
		}
	}

	UBlueprint* BP = Load<UBlueprint>(Path);
	const bool bNew = !BP;
	if (BP && (!BP->GeneratedClass || !BP->GeneratedClass->IsChildOf(EffectClass))) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a %s"), *Path, Kind));
	UClass* ParentClass = BP ? BP->GeneratedClass->GetSuperClass() : EffectClass;
	if (bNew)
	{
		if (!bWrite) return MakeErrorJson(FString::Printf(TEXT("There is no %s at '%s'"), Kind, *Path));
		const FString Error = WhyNotNew(Path);
		if (!Error.IsEmpty()) return MakeErrorJson(Error);
		if (Json->TryGetStringField(TEXT("parent"), ParentName) && !ParentName.IsEmpty())
		{
			ParentClass = FindClass(ParentName, EffectClass);
			if (!ParentClass) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a %s to derive from"), *ParentName, Kind));
		}
	}
	else if (Json->HasField(TEXT("parent"))) Problems.Add(0, TEXT("parent can only be given for a new asset (reparent_blueprint changes it later)"));

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	TArray<FString> Warnings;
	bool bSaved = false;
	const UObject* Parent = ParentClass->GetDefaultObject();
	if (bWrite)
	{
		// Tried out on a copy first: the effect itself is only touched (a new one only made) when everything went through.
		// CLAUDE-NOTE: the copy needs a name of its own. Under the name of the class defaults it blocks every later
		// rename of that Blueprint (fatal "Renaming an object on top of an existing object" on 5.8).
		UObject* Copy = nullptr;
		if (!Problems.Any())
		{
			TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);
			const UObject* Source = bNew ? Parent : BP->GeneratedClass->GetDefaultObject();
			Copy = StaticDuplicateObject(Source, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), Source->GetClass(), TEXT("BPMCP_EffectTryout")),
				RF_AllFlags & ~(RF_ClassDefaultObject | RF_ArchetypeObject | RF_Public | RF_Standalone));
			Apply(Copy, *Json, Problems);
			Warnings = Validate(Copy, &Problems);
		}
		if (!Problems.Any() && !bDryRun)
		{
			if (bNew) BP = FKismetEditorUtilities::CreateBlueprint(ParentClass, CreatePackage(*Path), *FPackageName::GetShortName(Path), BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
			if (!BP) return MakeErrorJson(TEXT("The Blueprint could not be created"));
			{
				const FScopedTransaction Transaction(FText::FromString(FString::Printf(TEXT("Edit %s"), Kind)));
				Apply(BP->GeneratedClass->GetDefaultObject(), *Json, Problems);
			}
			if (bNew) FAssetRegistryModule::AssetCreated(BP);
			FBlueprintEditorUtils::MarkBlueprintAsModified(BP);
			bSaved = SaveBlueprintPackage(BP); // compiles, which has the effect add its tags up again
			Describe(BP->GeneratedClass->GetDefaultObject(), Parent, Result);
		}
		else if (Copy && !Problems.Any()) Describe(Copy, Parent, Result);
		if (Copy) Copy->MarkAsGarbage();
	}
	else
	{
		const UObject* Defaults = BP->GeneratedClass->GetDefaultObject();
		Describe(Defaults, Parent, Result);
		Warnings = Validate(Defaults, nullptr);
	}
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: %s '%s'%s: %d problems"), Kind, *Path, bWrite ? TEXT(" (write)") : TEXT(""), Problems.Items.Num());
	Result->SetStringField(TEXT("path"), Path);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (!bWrite || bDryRun || bSaved));
	Result->SetBoolField(TEXT("written"), bWrite && !bDryRun && !Problems.Any());
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetArrayField(TEXT("warnings"), Strings(Warnings));
	return JsonToString(Result);
}
