// View models (MVVM) of a Widget Blueprint: which view models it has and which of their fields drive which widget
// properties. Everything goes through UMVVMEditorSubsystem, the same calls the View Bindings panel makes.
//
// CLAUDE-NOTE (2026-12-10): all or nothing like widget text. The edit runs in one undo transaction; the Blueprint is
// compiled after the transaction has closed (compiling inside it keeps old widget classes alive in the undo buffer);
// on any problem or new compile error the transaction is undone and the Blueprint compiled again.

#include "GameSystemsShared.h"
#include "MVVMEditorSubsystem.h"
#include "MVVMBlueprintView.h"
#include "MVVMBlueprintViewBinding.h"
#include "MVVMBlueprintViewModelContext.h"
#include "MVVMPropertyPath.h"
#include "Types/MVVMBindingMode.h"
#include "Types/MVVMFieldVariant.h"
#include "INotifyFieldValueChanged.h"
#include "WidgetBlueprint.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Widget.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "EditorAssetLibrary.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Misc/ScopeExit.h"

namespace BPMCPGameSystems
{
namespace
{
	UWidgetBlueprint* FindWidgetBlueprint(const FString& NameOrPath)
	{
		if (UWidgetBlueprint* ByPath = Load<UWidgetBlueprint>(NameOrPath)) return ByPath;
		if (NameOrPath.Contains(TEXT("/"))) return nullptr;
		TArray<FAssetData> Assets;
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByClass(UWidgetBlueprint::StaticClass()->GetClassPathName(), Assets, true);
		for (const FAssetData& Asset : Assets) if (Asset.AssetName.ToString() == NameOrPath) return Cast<UWidgetBlueprint>(Asset.GetAsset());
		return nullptr;
	}

	TArray<FString> CompileErrors(UBlueprint* BP)
	{
		FCompilerResultsLog Log;
		Log.bSilentMode = true;
		Log.bAnnotateMentionedNodes = false;
		FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipGarbageCollection, &Log);
		TArray<FString> Errors;
		for (const TSharedRef<FTokenizedMessage>& Message : Log.Messages) if (Message->GetSeverity() == EMessageSeverity::Error) Errors.Add(Message->ToText().ToString());
		return Errors;
	}

	FString PathText(const UWidgetBlueprint* BP, const UMVVMBlueprintView* View, const FMVVMBlueprintPropertyPath& Path)
	{
		FString Root = TEXT("self");
		if (Path.IsFromViewModel())
		{
			const FMVVMBlueprintViewModelContext* Context = View->FindViewModel(Path.GetViewModelId());
			Root = Context ? Context->GetViewModelName().ToString() : TEXT("(removed view model)");
		}
		else if (Path.IsFromWidget()) Root = Path.GetWidgetName().ToString();
		else if (Path.IsEmpty()) return FString();
		const FString Rest = Path.GetPropertyPath(BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass : BP->GeneratedClass);
		return Rest.IsEmpty() ? Root : Root + TEXT(".") + Rest;
	}

	/** "Name.Field.Field": a view model or a widget (or self), then properties or functions. */
	FString MakePath(const UWidgetBlueprint* BP, const UMVVMBlueprintView* View, const FString& Text, FMVVMBlueprintPropertyPath& Out)
	{
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT("."));
		if (Parts.Num() < 2) return FString::Printf(TEXT("'%s' is not Name.Field (a view model or widget, then its field)"), *Text);
		const UStruct* Scope = nullptr;
		if (const FMVVMBlueprintViewModelContext* Context = View->FindViewModel(FName(*Parts[0])))
		{
			Out.SetViewModelId(Context->GetViewModelId());
			Scope = Context->GetViewModelClass();
		}
		else if (const UWidget* Widget = BP->WidgetTree ? BP->WidgetTree->FindWidget(FName(*Parts[0])) : nullptr)
		{
			Out.SetWidgetName(Widget->GetFName());
			Scope = Widget->GetClass();
		}
		else if (Parts[0] == TEXT("self"))
		{
			Out.SetSelfContext();
			Scope = BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass : BP->GeneratedClass;
		}
		else
		{
			TArray<FString> Names;
			for (const FMVVMBlueprintViewModelContext& Other : View->GetViewModels()) Names.Add(Other.GetViewModelName().ToString());
			return FString::Printf(TEXT("'%s' is not a view model or a widget of this Blueprint. View models: %s"), *Parts[0], Names.Num() ? *FString::Join(Names, TEXT(", ")) : TEXT("(none)"));
		}
		for (int32 i = 1; i < Parts.Num(); i++)
		{
			if (!Scope) return FString::Printf(TEXT("'%s' has no fields, so '%s' cannot follow it"), *Parts[i - 1], *Parts[i]);
			const FProperty* Next = nullptr;
			const UClass* Class = Cast<UClass>(Scope);
			const UFunction* Function = Class ? Class->FindFunctionByName(FName(*Parts[i])) : nullptr;
			for (TFieldIterator<FProperty> It(Scope); It && !Function; ++It) if (It->GetAuthoredName() == Parts[i] || It->GetName() == Parts[i]) { Next = *It; break; }
			if (Function)
			{
				Out.AppendPropertyPath(BP, UE::MVVM::FMVVMConstFieldVariant(Function));
				Next = Function->GetReturnProperty();
			}
			else if (Next) Out.AppendPropertyPath(BP, UE::MVVM::FMVVMConstFieldVariant(Next));
			else
			{
				TArray<FString> Names;
				for (TFieldIterator<FProperty> It(Scope); It; ++It) if (It->HasAnyPropertyFlags(CPF_BlueprintVisible)) Names.Add(It->GetAuthoredName());
				Names.Sort();
				return FString::Printf(TEXT("%s has no field '%s'. It has: %s"), *Scope->GetName(), *Parts[i], *FString::Join(Names, TEXT(", ")).Left(1500));
			}
			const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Next);
			const FStructProperty* Struct = CastField<FStructProperty>(Next);
			Scope = Object ? static_cast<const UStruct*>(Object->PropertyClass) : Struct ? static_cast<const UStruct*>(Struct->Struct) : nullptr;
		}
		return FString();
	}

	void Describe(const UWidgetBlueprint* BP, const UMVVMBlueprintView* View, const TSharedRef<FJsonObject>& Result)
	{
		FJsonValues Models, Bindings;
		if (View)
		{
			for (const FMVVMBlueprintViewModelContext& Context : View->GetViewModels())
			{
				TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
				M->SetStringField(TEXT("name"), Context.GetViewModelName().ToString());
				M->SetStringField(TEXT("class"), Context.GetViewModelClass() ? ClassLabel(Context.GetViewModelClass()) : FString(TEXT("(missing)")));
				M->SetStringField(TEXT("creation"), StaticEnum<EMVVMBlueprintViewModelContextCreationType>()->GetNameStringByValue(static_cast<int64>(Context.CreationType)));
				if (!Context.GlobalViewModelIdentifier.IsNone()) M->SetStringField(TEXT("globalId"), Context.GlobalViewModelIdentifier.ToString());
				if (!Context.ViewModelPropertyPath.IsEmpty()) M->SetStringField(TEXT("propertyPath"), Context.ViewModelPropertyPath);
				Models.Add(MakeShared<FJsonValueObject>(M));
			}
			for (const FMVVMBlueprintViewBinding& Binding : View->GetBindings())
			{
				TSharedRef<FJsonObject> B = MakeShared<FJsonObject>();
				B->SetStringField(TEXT("from"), PathText(BP, View, Binding.SourcePath));
				B->SetStringField(TEXT("to"), PathText(BP, View, Binding.DestinationPath));
				B->SetStringField(TEXT("mode"), StaticEnum<EMVVMBindingMode>()->GetNameStringByValue(static_cast<int64>(Binding.BindingType)));
				B->SetBoolField(TEXT("enabled"), Binding.bEnabled);
				if (Binding.Conversion.SourceToDestinationConversion || Binding.Conversion.DestinationToSourceConversion) B->SetBoolField(TEXT("converted"), true);
				Bindings.Add(MakeShared<FJsonValueObject>(B));
			}
		}
		Result->SetArrayField(TEXT("viewModels"), Models);
		Result->SetArrayField(TEXT("bindings"), Bindings);
	}

	void Edit(UMVVMEditorSubsystem* Subsystem, UWidgetBlueprint* BP, const FJsonValues& Models, const FJsonValues& Bindings, FProblems& Problems)
	{
		UMVVMBlueprintView* View = Subsystem->RequestView(BP);
		if (!View) { Problems.Add(0, TEXT("the Blueprint could not get a view (is the ModelViewViewModel plugin on?)")); return; }
		View->Modify();
		// Removals of bindings go first: once a view model is gone, its bindings can no longer be found by name.
		auto EditBindings = [&](bool bRemovals)
		{
			for (const TSharedPtr<FJsonValue>& Item : Bindings)
			{
				const TSharedPtr<FJsonObject> B = Item->AsObject();
				FString From, To, Mode;
				bool bRemove = false, bEnabled = true;
				if (!B.IsValid() || !B->TryGetStringField(TEXT("from"), From) || !B->TryGetStringField(TEXT("to"), To)) { if (!bRemovals) Problems.Add(0, TEXT("a binding needs from and to")); continue; }
				B->TryGetBoolField(TEXT("remove"), bRemove);
				if (bRemove != bRemovals) continue;
				const FString Label = From + TEXT(" -> ") + To;
				FMVVMBlueprintViewBinding* Found = nullptr;
				for (FMVVMBlueprintViewBinding& Binding : View->GetBindings())
				{
					if (PathText(BP, View, Binding.SourcePath) == From && PathText(BP, View, Binding.DestinationPath) == To) { Found = &Binding; break; }
				}
				if (bRemove)
				{
					if (!Found) Problems.Add(0, FString::Printf(TEXT("there is no binding %s to remove"), *Label));
					else Subsystem->RemoveBinding(BP, *Found);
					continue;
				}
				EMVVMBindingMode Type = Found ? Found->BindingType : EMVVMBindingMode::OneWayToDestination;
				if (B->TryGetStringField(TEXT("mode"), Mode))
				{
					const int64 Value = StaticEnum<EMVVMBindingMode>()->GetValueByNameString(Mode == TEXT("OneWay") ? TEXT("OneWayToDestination") : Mode == TEXT("OneTime") ? TEXT("OneTimeToDestination") : Mode);
					if (Value == INDEX_NONE) { Problems.Add(0, FString::Printf(TEXT("%s: '%s' is not a mode. Use OneWay, TwoWay, OneTime or OneWayToSource"), *Label, *Mode)); continue; }
					Type = static_cast<EMVVMBindingMode>(Value);
				}
				if (!Found)
				{
					FMVVMBlueprintPropertyPath Source, Destination;
					FString Why = MakePath(BP, View, From, Source);
					if (Why.IsEmpty()) Why = MakePath(BP, View, To, Destination);
					if (!Why.IsEmpty()) { Problems.Add(0, FString::Printf(TEXT("%s: %s"), *Label, *Why)); continue; }
					Found = &Subsystem->AddBinding(BP);
					Subsystem->SetSourcePathForBinding(BP, *Found, Source);
					Subsystem->SetDestinationPathForBinding(BP, *Found, Destination, /*bAllowEventConversion=*/false);
				}
				Subsystem->SetBindingTypeForBinding(BP, *Found, Type);
				if (B->TryGetBoolField(TEXT("enabled"), bEnabled)) Subsystem->SetEnabledForBinding(BP, *Found, bEnabled);
			}
		};
		EditBindings(true);
		for (const TSharedPtr<FJsonValue>& Item : Models)
		{
			const TSharedPtr<FJsonObject> M = Item->AsObject();
			FString Name, ClassName, Creation, Text;
			bool bRemove = false;
			if (!M.IsValid() || !M->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty()) { Problems.Add(0, TEXT("a view model needs a name")); continue; }
			M->TryGetStringField(TEXT("class"), ClassName);
			M->TryGetBoolField(TEXT("remove"), bRemove);
			const FMVVMBlueprintViewModelContext* Existing = View->FindViewModel(FName(*Name));
			if (bRemove)
			{
				if (!Existing) Problems.Add(0, FString::Printf(TEXT("there is no view model '%s' to remove"), *Name));
				else Subsystem->RemoveViewModel(BP, *Name);
				continue;
			}
			UClass* Class = ClassName.IsEmpty() ? nullptr : FindClass(ClassName, UObject::StaticClass());
			if (!ClassName.IsEmpty() && (!Class || !Class->ImplementsInterface(UNotifyFieldValueChanged::StaticClass())))
			{
				Problems.Add(0, FString::Printf(TEXT("%s: '%s' is not a view model class (a class that derives from MVVMViewModelBase, by name or Blueprint asset path)"), *Name, *ClassName));
				continue;
			}
			FGuid Id;
			FText Why;
			if (!Existing)
			{
				if (!Class) { Problems.Add(0, FString::Printf(TEXT("%s: a new view model needs a class"), *Name)); continue; }
				Id = Subsystem->AddViewModel(BP, Class);
				const FMVVMBlueprintViewModelContext* Added = View->FindViewModel(Id);
				if (!Added) { Problems.Add(0, FString::Printf(TEXT("%s: the view model could not be added"), *Name)); continue; }
				if (Added->GetViewModelName() != FName(*Name) && !Subsystem->RenameViewModel(BP, Added->GetViewModelName(), *Name, Why))
				{
					Problems.Add(0, FString::Printf(TEXT("%s: %s"), *Name, *Why.ToString()));
					continue;
				}
			}
			else
			{
				Id = Existing->GetViewModelId();
				if (Class && Class != Existing->GetViewModelClass() && !Subsystem->ReparentViewModel(BP, *Name, Class, Why))
				{
					Problems.Add(0, FString::Printf(TEXT("%s: %s"), *Name, *Why.ToString()));
					continue;
				}
			}
			FMVVMBlueprintViewModelContext* Context = View->FindViewModel(Id);
			if (!Context) continue;
			if (M->TryGetStringField(TEXT("creation"), Creation))
			{
				const int64 Value = StaticEnum<EMVVMBlueprintViewModelContextCreationType>()->GetValueByNameString(Creation);
				if (Value == INDEX_NONE) Problems.Add(0, FString::Printf(TEXT("%s: '%s' is not a way to create it. Use Manual, CreateInstance, GlobalViewModelCollection, PropertyPath or Resolver"), *Name, *Creation));
				else Context->CreationType = static_cast<EMVVMBlueprintViewModelContextCreationType>(Value);
			}
			if (M->TryGetStringField(TEXT("globalId"), Text)) Context->GlobalViewModelIdentifier = FName(*Text);
			if (M->TryGetStringField(TEXT("propertyPath"), Text)) Context->ViewModelPropertyPath = Text;
		}

		EditBindings(false);
	}
}

FString HandleViewModels(const FString& Body)
{
	const TSharedPtr<FJsonObject> Json = Parse(Body);
	FString Name;
	bool bDryRun = false;
	if (!Json.IsValid() || !Json->TryGetStringField(TEXT("blueprint"), Name) || Name.IsEmpty()) return Error(TEXT("Missing required field: blueprint"));
	UWidgetBlueprint* BP = FindWidgetBlueprint(Name);
	if (!BP) return Error(FString::Printf(TEXT("There is no Widget Blueprint '%s'"), *Name));
	UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
	if (!Subsystem) return Error(TEXT("The view model editor is not available"));
	const FJsonValues Empty;
	const FJsonValues* Models = &Empty;
	const FJsonValues* Bindings = &Empty;
	Json->TryGetArrayField(TEXT("viewModels"), Models);
	Json->TryGetArrayField(TEXT("bindings"), Bindings);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	const bool bWrite = Models->Num() > 0 || Bindings->Num() > 0;

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("blueprint"), BP->GetPackage()->GetName());
	FProblems Problems;
	TArray<FString> Errors;
	bool bSaved = false, bRestored = true;
	if (bWrite)
	{
		if (GEditor->PlayWorld) return Error(TEXT("Play-in-editor is running. Stop it first"));
		if (GEditor->IsTransactionActive()) return Error(TEXT("An undo transaction is open (begin_transaction?). Call end_transaction first"));
		// A commandlet has no undo buffer; lend it one for this call.
		const bool bTemporaryUndo = !GEditor->Trans;
		if (bTemporaryUndo) GEditor->Trans = GEditor->CreateTrans();
		ON_SCOPE_EXIT
		{
			if (bTemporaryUndo)
			{
				GEditor->Trans->Reset(FText::FromString(TEXT("View model edit finished")));
				GEditor->Trans = nullptr;
			}
		};
		const bool bWasDirty = BP->GetPackage()->IsDirty();
		const int32 ErrorsBefore = BP->Status == BS_Error ? CompileErrors(BP).Num() : 0;
		const FGuid Previous = GEditor->Trans->GetUndoContext(false).TransactionId;
		GEditor->BeginTransaction(FText::FromString(TEXT("Edit view models")));
		BP->Modify();
		Edit(Subsystem, BP, *Models, *Bindings, Problems);
		GEditor->EndTransaction();
		if (!Problems.Any())
		{
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			Errors = CompileErrors(BP);
			if (Errors.Num() > ErrorsBefore) for (const FString& Message : Errors) Problems.Add(0, TEXT("does not compile: ") + Message);
		}
		if (!Problems.Any()) Describe(BP, Subsystem->GetView(BP), Result);
		if (Problems.Any() || bDryRun)
		{
			if (GEditor->Trans->GetUndoContext(false).TransactionId != Previous) bRestored = GEditor->UndoTransaction(/*bCanRedo=*/false);
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			bRestored = CompileErrors(BP).Num() <= ErrorsBefore && bRestored;
			if (bRestored && !bWasDirty) BP->GetPackage()->SetDirtyFlag(false);
			if (!bRestored) Problems.Add(0, TEXT("the Blueprint could not be put back as it was; check it before saving"));
		}
		else bSaved = UEditorAssetLibrary::SaveLoadedAsset(BP, /*bOnlyIfIsDirty=*/false);
	}
	if (!bWrite || Problems.Any()) Describe(BP, Subsystem->GetView(BP), Result);
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: view models of '%s'%s: %d problems"), *BP->GetName(), bWrite ? (bDryRun ? TEXT(" (dry run)") : TEXT(" (write)")) : TEXT(""), Problems.Items.Num());
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (!bWrite || bDryRun || bSaved));
	Result->SetBoolField(TEXT("written"), bWrite && !bDryRun && !Problems.Any());
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	return ToJson(Result);
}
}
