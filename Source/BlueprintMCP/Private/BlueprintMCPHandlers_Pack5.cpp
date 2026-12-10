#include "BlueprintMCPServer.h"
#include "BlueprintMCPAssetEdit.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/DeveloperSettings.h"
#include "Editor.h"
#include "EnhancedInputSubsystems.h"
#include "EnhancedPlayerInput.h"
#include "Engine/LocalPlayer.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/UserDefinedEnum.h"
#include "Kismet2/EnumEditorUtils.h"
#include "Misc/PackageName.h"
#include "PhysicsAssetUtils.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

// ============================================================
// CLAUDE-NOTE (2026-12-10): pack 5, the C++ half: project settings, user-defined enums and physics assets.
// Each write checks everything first and changes nothing when something is wrong; what it reports afterwards is
// read back from the object (settings: from the .ini file).
// ============================================================

namespace BPMCPPack5
{
	using namespace BPMCPAssetEdit;

	// ---------- project settings ----------

	bool IsSettingsClass(const UClass* Class)
	{
		return Class->HasAnyClassFlags(CLASS_Config) && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists)
			&& (Class->HasAnyClassFlags(CLASS_DefaultConfig) || Class->IsChildOf(UDeveloperSettings::StaticClass()));
	}

	UClass* FindSettingsClass(const FString& Name)
	{
		if (Name.StartsWith(TEXT("/"))) return LoadObject<UClass>(nullptr, *Name, nullptr, LOAD_NoWarn | LOAD_Quiet);
		for (TObjectIterator<UClass> It; It; ++It)
		{
			if (IsSettingsClass(*It) && (It->GetName() == Name || It->GetName() == Name.RightChop(1) && Name.StartsWith(TEXT("U")))) return *It;
		}
		return nullptr;
	}

	FString WhereSaved(const UClass* Class)
	{
		return Class->HasAnyClassFlags(CLASS_DefaultConfig)
			? FString::Printf(TEXT("project Config/Default%s.ini"), *Class->ClassConfigName.ToString())
			: FString::Printf(TEXT("this user's Saved/Config %s.ini"), *Class->ClassConfigName.ToString());
	}

	FString ExportValue(const FProperty* Prop, const UObject* Object)
	{
		FString Text;
		Prop->ExportTextItem_Direct(Text, Prop->ContainerPtrToValuePtr<void>(Object), nullptr, const_cast<UObject*>(Object), PPF_None);
		return Text;
	}

	// ---------- physics assets ----------

	FJsonValues Vec(const FVector& V)
	{
		return { MakeShared<FJsonValueNumber>(V.X), MakeShared<FJsonValueNumber>(V.Y), MakeShared<FJsonValueNumber>(V.Z) };
	}

	FJsonValues Rot(const FRotator& R)
	{
		return { MakeShared<FJsonValueNumber>(R.Pitch), MakeShared<FJsonValueNumber>(R.Yaw), MakeShared<FJsonValueNumber>(R.Roll) };
	}

	bool ReadVec(const TSharedPtr<FJsonObject>& Json, const TCHAR* Field, FVector& Out)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!Json->TryGetArrayField(Field, Values) || Values->Num() != 3) return false;
		Out = FVector((*Values)[0]->AsNumber(), (*Values)[1]->AsNumber(), (*Values)[2]->AsNumber());
		return true;
	}

	const TCHAR* PhysicsTypeName(EPhysicsType Type)
	{
		return Type == PhysType_Kinematic ? TEXT("Kinematic") : Type == PhysType_Simulated ? TEXT("Simulated") : TEXT("Default");
	}

	bool ParsePhysicsType(const FString& Text, EPhysicsType& Out)
	{
		if (Text == TEXT("Default")) Out = PhysType_Default;
		else if (Text == TEXT("Kinematic")) Out = PhysType_Kinematic;
		else if (Text == TEXT("Simulated")) Out = PhysType_Simulated;
		else return false;
		return true;
	}

	TSharedPtr<FJsonValue> LimitValue(EAngularConstraintMotion Motion, float Angle)
	{
		if (Motion == ACM_Free) return MakeShared<FJsonValueString>(TEXT("free"));
		if (Motion == ACM_Locked) return MakeShared<FJsonValueString>(TEXT("locked"));
		return MakeShared<FJsonValueNumber>(Angle);
	}

	/** A limit is "free", "locked" or an angle in degrees. */
	bool ParseLimit(const TSharedPtr<FJsonObject>& Json, const TCHAR* Field, bool& bHas, EAngularConstraintMotion& Motion, float& Angle)
	{
		bHas = Json->HasField(Field);
		if (!bHas) return true;
		FString Text;
		double Number = 0;
		if (Json->TryGetNumberField(Field, Number))
		{
			Motion = ACM_Limited;
			Angle = static_cast<float>(Number);
			return Number >= 0 && Number <= 180;
		}
		if (!Json->TryGetStringField(Field, Text)) return false;
		if (Text == TEXT("free")) Motion = ACM_Free;
		else if (Text == TEXT("locked")) Motion = ACM_Locked;
		else return false;
		return true;
	}

	TSharedRef<FJsonObject> DescribePhysicsAsset(UPhysicsAsset* Asset)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("path"), Asset->GetPackage()->GetName());
		const USkeletalMesh* Mesh = Asset->GetPreviewMesh();
		if (Mesh) Out->SetStringField(TEXT("mesh"), Mesh->GetPackage()->GetName());
		FJsonValues Bodies;
		for (const USkeletalBodySetup* Body : Asset->SkeletalBodySetups)
		{
			if (!Body) continue;
			TSharedRef<FJsonObject> B = MakeShared<FJsonObject>();
			B->SetStringField(TEXT("bone"), Body->BoneName.ToString());
			B->SetStringField(TEXT("physics"), PhysicsTypeName(Body->PhysicsType));
			B->SetNumberField(TEXT("massScale"), Body->DefaultInstance.MassScale);
			FJsonValues Shapes;
			for (const FKSphereElem& E : Body->AggGeom.SphereElems)
			{
				TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
				S->SetStringField(TEXT("type"), TEXT("sphere"));
				S->SetArrayField(TEXT("center"), Vec(E.Center));
				S->SetNumberField(TEXT("radius"), E.Radius);
				Shapes.Add(MakeShared<FJsonValueObject>(S));
			}
			for (const FKBoxElem& E : Body->AggGeom.BoxElems)
			{
				TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
				S->SetStringField(TEXT("type"), TEXT("box"));
				S->SetArrayField(TEXT("center"), Vec(E.Center));
				S->SetArrayField(TEXT("rotation"), Rot(E.Rotation));
				S->SetArrayField(TEXT("size"), Vec(FVector(E.X, E.Y, E.Z)));
				Shapes.Add(MakeShared<FJsonValueObject>(S));
			}
			for (const FKSphylElem& E : Body->AggGeom.SphylElems)
			{
				TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
				S->SetStringField(TEXT("type"), TEXT("capsule"));
				S->SetArrayField(TEXT("center"), Vec(E.Center));
				S->SetArrayField(TEXT("rotation"), Rot(E.Rotation));
				S->SetNumberField(TEXT("radius"), E.Radius);
				S->SetNumberField(TEXT("length"), E.Length);
				Shapes.Add(MakeShared<FJsonValueObject>(S));
			}
			B->SetArrayField(TEXT("shapes"), Shapes);
			B->SetNumberField(TEXT("otherShapes"), Body->AggGeom.GetElementCount() - Shapes.Num());
			Bodies.Add(MakeShared<FJsonValueObject>(B));
		}
		Out->SetArrayField(TEXT("bodies"), Bodies);
		FJsonValues Constraints;
		for (const UPhysicsConstraintTemplate* Template : Asset->ConstraintSetup)
		{
			if (!Template) continue;
			const FConstraintInstance& I = Template->DefaultInstance;
			TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
			C->SetStringField(TEXT("name"), I.JointName.ToString());
			C->SetStringField(TEXT("child"), I.ConstraintBone1.ToString());
			C->SetStringField(TEXT("parent"), I.ConstraintBone2.ToString());
			C->SetField(TEXT("swing1"), LimitValue(I.GetAngularSwing1Motion(), I.GetAngularSwing1Limit()));
			C->SetField(TEXT("swing2"), LimitValue(I.GetAngularSwing2Motion(), I.GetAngularSwing2Limit()));
			C->SetField(TEXT("twist"), LimitValue(I.GetAngularTwistMotion(), I.GetAngularTwistLimit()));
			Constraints.Add(MakeShared<FJsonValueObject>(C));
		}
		Out->SetArrayField(TEXT("constraints"), Constraints);
		return Out;
	}

	struct FShapePlan
	{
		FString Type;
		FVector Center = FVector::ZeroVector;
		FVector RotationVec = FVector::ZeroVector;
		FVector Size = FVector(10);
		double Radius = 10, Length = 20;
	};

	struct FBodyPlan
	{
		FName Bone;
		bool bRemove = false, bHasPhysics = false, bHasMass = false, bHasShapes = false;
		EPhysicsType Physics = PhysType_Default;
		double MassScale = 1;
		TArray<FShapePlan> Shapes;
	};

	struct FConstraintPlan
	{
		int32 Index = INDEX_NONE;
		bool bSwing1 = false, bSwing2 = false, bTwist = false;
		EAngularConstraintMotion Swing1Motion = ACM_Limited, Swing2Motion = ACM_Limited, TwistMotion = ACM_Limited;
		float Swing1 = 0, Swing2 = 0, Twist = 0;
	};
}

// ============================================================
// POST /api/project-settings  { action: list|read|write, class, filter, values: {Property: "text"}, dryRun }
// ============================================================
FString FBlueprintMCPServer::HandleProjectSettings(const FString& Body)
{
	using namespace BPMCPPack5;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Action = TEXT("list"), ClassName, Filter;
	Json->TryGetStringField(TEXT("action"), Action);
	Json->TryGetStringField(TEXT("class"), ClassName);
	Json->TryGetStringField(TEXT("filter"), Filter);
	bool bDryRun = false;
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();

	if (Action == TEXT("list"))
	{
		TArray<const UClass*> Classes;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			if (IsSettingsClass(*It) && (Filter.IsEmpty() || It->GetName().Contains(Filter) || It->GetDisplayNameText().ToString().Contains(Filter))) Classes.Add(*It);
		}
		Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
		FJsonValues Rows;
		for (const UClass* Class : Classes)
		{
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("class"), Class->GetName());
			Row->SetStringField(TEXT("title"), Class->GetDisplayNameText().ToString());
			Row->SetStringField(TEXT("savedIn"), WhereSaved(Class));
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Result->SetArrayField(TEXT("sections"), Rows);
		return JsonToString(Result);
	}

	if (ClassName.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: class"));
	UClass* Class = FindSettingsClass(ClassName);
	if (!Class || !IsSettingsClass(Class))
	{
		return MakeErrorJson(FString::Printf(TEXT("'%s' is not a settings section. List them with action=list and a filter"), *ClassName));
	}
	UObject* Settings = Class->GetDefaultObject();
	Result->SetStringField(TEXT("class"), Class->GetName());
	Result->SetStringField(TEXT("savedIn"), WhereSaved(Class));

	auto ConfigProp = [Class](const FString& Name) -> FProperty*
	{
		FProperty* Prop = Class->FindPropertyByName(FName(*Name));
		return Prop && Prop->HasAnyPropertyFlags(CPF_Config) ? Prop : nullptr;
	};
	auto AddValues = [&](const TArray<FString>* Only)
	{
		TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(Class); It; ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_Config) || It->HasAnyPropertyFlags(CPF_Deprecated)) continue;
			const FString Name = It->GetName();
			if (Only ? !Only->Contains(Name) : (!Filter.IsEmpty() && !Name.Contains(Filter))) continue;
			Values->SetStringField(Name, ExportValue(*It, Settings));
		}
		Result->SetObjectField(TEXT("values"), Values);
	};

	if (Action == TEXT("read"))
	{
		AddValues(nullptr);
		return JsonToString(Result);
	}
	if (Action != TEXT("write")) return MakeErrorJson(TEXT("action must be list, read or write"));

	const TSharedPtr<FJsonObject>* Values = nullptr;
	if (!Json->TryGetObjectField(TEXT("values"), Values) || (*Values)->Values.Num() == 0) return MakeErrorJson(TEXT("Missing required field: values"));
	FProblems Problems;
	TArray<TPair<FProperty*, FString>> Plan;
	for (const auto& Pair : (*Values)->Values)
	{
		const FString Key(*Pair.Key);
		FString Text;
		// Numbers and booleans may be given as such; anything else as Unreal text.
		if (!Pair.Value->TryGetString(Text))
		{
			bool bFlag = false;
			double Number = 0;
			if (Pair.Value->TryGetBool(bFlag)) Text = bFlag ? TEXT("True") : TEXT("False");
			else if (Pair.Value->TryGetNumber(Number)) Text = FString::SanitizeFloat(Number);
			else { Problems.Add(0, FString::Printf(TEXT("%s: give the value as text, a number or true/false"), *Key)); continue; }
		}
		FProperty* Prop = ConfigProp(Key);
		if (!Prop)
		{
			Problems.Add(0, FString::Printf(TEXT("%s has no setting '%s'. Read the section to see its names"), *Class->GetName(), *Key));
			continue;
		}
		// Tried on a scratch value first, so a value Unreal cannot read changes nothing.
		void* Scratch = Prop->AllocateAndInitializeValue();
		const bool bReadable = Prop->ImportText_Direct(*Text, Scratch, Settings, PPF_None) != nullptr;
		Prop->DestroyAndFreeValue(Scratch);
		if (!bReadable) Problems.Add(0, FString::Printf(TEXT("%s: '%s' is not a value of type %s. It reads now: %s"), *Key, *Text, *Prop->GetCPPType(), *ExportValue(Prop, Settings)));
		else Plan.Emplace(Prop, Text);
	}
	if (!Problems.Any() && !bDryRun)
	{
		for (const TPair<FProperty*, FString>& Step : Plan)
		{
			FProperty* Prop = Step.Key;
			const FString Before = ExportValue(Prop, Settings);
			Settings->PreEditChange(Prop);
			Prop->ImportText_Direct(*Step.Value, Prop->ContainerPtrToValuePtr<void>(Settings), Settings, PPF_None);
			const FString Wanted = ExportValue(Prop, Settings);
			FPropertyChangedEvent Event(Prop, EPropertyChangeType::ValueSet);
			Settings->PostEditChangeProperty(Event);
			if (Class->HasAnyClassFlags(CLASS_DefaultConfig)) Settings->UpdateSinglePropertyInConfigFile(Prop, Settings->GetDefaultConfigFilename());
			else Settings->SaveConfig();
			// CLAUDE-NOTE: the proof is what the .ini gives back, not the value just set: read-only config files (Perforce)
			// make the write a silent no-op.
			Settings->ReloadConfig();
			const FString After = ExportValue(Prop, Settings);
			if (After != Wanted)
			{
				Problems.Add(0, FString::Printf(TEXT("%s was set to %s but the config file gives back %s (was %s). Is %s read-only?"),
					*Prop->GetName(), *Wanted, *After, *Before, *WhereSaved(Class)));
			}
		}
	}
	TArray<FString> Names;
	for (const TPair<FProperty*, FString>& Step : Plan) Names.Add(Step.Key->GetName());
	AddValues(&Names);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("success"), !Problems.Any());
	return JsonToString(Result);
}

// ============================================================
// POST /api/edit-enum  { path, entries: [display names, in order], rename: {Old: New}, allowRemove, dryRun }
// Without entries and rename it reads.
// ============================================================
FString FBlueprintMCPServer::HandleEditEnum(const FString& Body)
{
	using namespace BPMCPPack5;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path;
	if (!Json->TryGetStringField(TEXT("path"), Path) || Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	UUserDefinedEnum* Enum = Load<UUserDefinedEnum>(Path);
	if (!Enum) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a user-defined enum asset"), *Path));
	bool bDryRun = false, bAllowRemove = false;
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	Json->TryGetBoolField(TEXT("allowRemove"), bAllowRemove);

	auto Names = [Enum]()
	{
		TArray<FString> Out;
		for (int32 i = 0; i < Enum->NumEnums() - 1; ++i) Out.Add(Enum->GetDisplayNameTextByIndex(i).ToString());
		return Out;
	};
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("path"), Enum->GetPackage()->GetName());

	const TArray<TSharedPtr<FJsonValue>>* EntriesJson = nullptr;
	const TSharedPtr<FJsonObject>* RenameJson = nullptr;
	const bool bHasEntries = Json->TryGetArrayField(TEXT("entries"), EntriesJson);
	const bool bHasRename = Json->TryGetObjectField(TEXT("rename"), RenameJson) && (*RenameJson)->Values.Num() > 0;
	if (!bHasEntries && !bHasRename)
	{
		Result->SetArrayField(TEXT("entries"), Strings(Names()));
		return JsonToString(Result);
	}

	FProblems Problems;
	TArray<FString> Current = Names();
	// What every entry will be called once the renames are done; same order as now.
	TArray<FString> Renamed = Current;
	if (bHasRename)
	{
		for (const auto& Pair : (*RenameJson)->Values)
		{
			const FString From(*Pair.Key);
			const FString To = Pair.Value->AsString();
			const int32 Index = Current.IndexOfByKey(From);
			if (Index == INDEX_NONE) Problems.Add(0, FString::Printf(TEXT("rename: there is no entry '%s' (entries: %s)"), *From, *FString::Join(Current, TEXT(", "))));
			else if (To.TrimStartAndEnd().IsEmpty()) Problems.Add(0, FString::Printf(TEXT("rename: '%s' needs a new name"), *From));
			else Renamed[Index] = To;
		}
	}
	TArray<FString> Wanted = Renamed;
	if (bHasEntries)
	{
		Wanted.Reset();
		for (const TSharedPtr<FJsonValue>& Value : *EntriesJson)
		{
			const FString Name = Value->AsString().TrimStartAndEnd();
			if (Name.IsEmpty()) Problems.Add(0, TEXT("entries: an entry has no name"));
			else Wanted.Add(Name);
		}
		if (Wanted.Num() == 0) Problems.Add(0, TEXT("entries: an enum needs at least one entry"));
	}
	TSet<FString> Seen;
	for (const FString& Name : Wanted)
	{
		bool bAlready = false;
		Seen.Add(Name, &bAlready);
		if (bAlready) Problems.Add(0, FString::Printf(TEXT("'%s' is there twice"), *Name));
	}
	TArray<FString> Removed, Added;
	for (const FString& Name : Renamed) if (!Wanted.Contains(Name)) Removed.Add(Name);
	for (const FString& Name : Wanted) if (!Renamed.Contains(Name)) Added.Add(Name);
	if (Removed.Num() && !bAllowRemove)
	{
		Problems.Add(0, FString::Printf(TEXT("entries leaves out %s. Blueprints that use a removed entry break: pass allowRemove=true to remove, or rename to rename"),
			*FString::Join(Removed, TEXT(", "))));
	}

	bool bSaved = false;
	if (!Problems.Any() && !bDryRun)
	{
		for (int32 i = 0; i < Renamed.Num(); ++i)
		{
			if (Renamed[i] != Current[i]) FEnumEditorUtils::SetEnumeratorDisplayName(Enum, i, FText::FromString(Renamed[i]));
		}
		for (const FString& Name : Removed) FEnumEditorUtils::RemoveEnumeratorFromUserDefinedEnum(Enum, Names().IndexOfByKey(Name));
		for (const FString& Name : Added)
		{
			FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum(Enum);
			FEnumEditorUtils::SetEnumeratorDisplayName(Enum, Enum->NumEnums() - 2, FText::FromString(Name));
		}
		for (int32 Target = 0; Target < Wanted.Num(); ++Target)
		{
			const int32 At = Names().IndexOfByKey(Wanted[Target]);
			if (At != INDEX_NONE && At != Target) FEnumEditorUtils::MoveEnumeratorInUserDefinedEnum(Enum, At, Target);
		}
		if (Names() != Wanted)
		{
			Problems.Add(0, FString::Printf(TEXT("the enum now reads %s, not what was asked. Is a name not allowed?"), *FString::Join(Names(), TEXT(", "))));
		}
		bSaved = SaveGenericPackage(Enum);
	}
	Result->SetArrayField(TEXT("entries"), Strings(Names()));
	Result->SetArrayField(TEXT("added"), Strings(Added));
	Result->SetArrayField(TEXT("removed"), Strings(Removed));
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (bDryRun || bSaved));
	return JsonToString(Result);
}

// ============================================================
// POST /api/physics-asset
//   { action: read, path }
//   { action: create, path, mesh, shape: capsule|box|sphere, minBoneSize, assignToMesh }
//   { action: write, path, bodies: [{bone, remove, physics, massScale, shapes:[...]}], constraints: [{child, swing1, swing2, twist}], dryRun }
// ============================================================
FString FBlueprintMCPServer::HandlePhysicsAsset(const FString& Body)
{
	using namespace BPMCPPack5;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Action = TEXT("read"), Path;
	Json->TryGetStringField(TEXT("action"), Action);
	if (!Json->TryGetStringField(TEXT("path"), Path) || Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	bool bDryRun = false;
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);

	if (Action == TEXT("create"))
	{
		FString MeshPath, Shape = TEXT("capsule");
		Json->TryGetStringField(TEXT("mesh"), MeshPath);
		Json->TryGetStringField(TEXT("shape"), Shape);
		USkeletalMesh* Mesh = Load<USkeletalMesh>(MeshPath);
		if (!Mesh) return MakeErrorJson(FString::Printf(TEXT("mesh '%s' is not a Skeletal Mesh"), *MeshPath));
		if (Load<UPhysicsAsset>(Path)) return MakeErrorJson(FString::Printf(TEXT("'%s' exists already. Change it with action=write"), *Path));
		const FString Why = WhyNotNew(Path);
		if (!Why.IsEmpty()) return MakeErrorJson(Why);
		FPhysAssetCreateParams Params;
		if (Shape == TEXT("box")) Params.GeomType = EFG_Box;
		else if (Shape == TEXT("sphere")) Params.GeomType = EFG_Sphere;
		else if (Shape == TEXT("capsule")) Params.GeomType = EFG_Sphyl;
		else return MakeErrorJson(TEXT("shape must be capsule, box or sphere"));
		double MinBoneSize = 0;
		if (Json->TryGetNumberField(TEXT("minBoneSize"), MinBoneSize)) Params.MinBoneSize = static_cast<float>(MinBoneSize);
		bool bAssign = false;
		Json->TryGetBoolField(TEXT("assignToMesh"), bAssign);
		UPackage* Package = CreatePackage(*Path);
		UPhysicsAsset* Asset = NewObject<UPhysicsAsset>(Package, *FPackageName::GetShortName(Path), RF_Public | RF_Standalone | RF_Transactional);
		FText Error;
		if (!FPhysicsAssetUtils::CreateFromSkeletalMesh(Asset, Mesh, Params, Error, bAssign, /*bShowProgress=*/false) || Asset->SkeletalBodySetups.Num() == 0)
		{
			Discard(Asset);
			return MakeErrorJson(FString::Printf(TEXT("No physics asset could be made from %s: %s"), *MeshPath,
				Error.IsEmpty() ? TEXT("no bone is larger than minBoneSize") : *Error.ToString()));
		}
		// The mesh the bodies were fitted to is also the one the asset is previewed and checked against.
		Asset->SetPreviewMesh(Mesh);
		FAssetRegistryModule::AssetCreated(Asset);
		Package->MarkPackageDirty();
		const bool bSaved = SaveGenericPackage(Asset);
		if (bAssign) SaveGenericPackage(Mesh);
		TSharedRef<FJsonObject> Result = DescribePhysicsAsset(Asset);
		Result->SetBoolField(TEXT("created"), true);
		Result->SetBoolField(TEXT("assigned"), bAssign && Mesh->GetPhysicsAsset() == Asset);
		Result->SetBoolField(TEXT("saved"), bSaved);
		Result->SetBoolField(TEXT("success"), bSaved);
		Result->SetArrayField(TEXT("problems"), {});
		return JsonToString(Result);
	}

	UPhysicsAsset* Asset = Load<UPhysicsAsset>(Path);
	if (!Asset) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a Physics Asset"), *Path));
	if (Action == TEXT("read")) return JsonToString(DescribePhysicsAsset(Asset));
	if (Action != TEXT("write")) return MakeErrorJson(TEXT("action must be read, create or write"));

	FProblems Problems;
	const USkeletalMesh* Mesh = Asset->GetPreviewMesh();
	TArray<FBodyPlan> BodyPlans;
	const TArray<TSharedPtr<FJsonValue>>* BodiesJson = nullptr;
	if (Json->TryGetArrayField(TEXT("bodies"), BodiesJson))
	{
		for (const TSharedPtr<FJsonValue>& Value : *BodiesJson)
		{
			const TSharedPtr<FJsonObject> B = Value->AsObject();
			FString Bone, Physics;
			if (!B.IsValid() || !B->TryGetStringField(TEXT("bone"), Bone)) { Problems.Add(0, TEXT("a body has no bone")); continue; }
			FBodyPlan Plan;
			Plan.Bone = FName(*Bone);
			B->TryGetBoolField(TEXT("remove"), Plan.bRemove);
			const bool bExists = Asset->FindBodyIndex(Plan.Bone) != INDEX_NONE;
			if (Plan.bRemove && !bExists) Problems.Add(0, FString::Printf(TEXT("body '%s': there is none to remove"), *Bone));
			if (!bExists && !Plan.bRemove)
			{
				if (!Mesh) Problems.Add(0, FString::Printf(TEXT("body '%s': the asset has no preview mesh to check the bone against, so no body can be added"), *Bone));
				else if (Mesh->GetRefSkeleton().FindBoneIndex(Plan.Bone) == INDEX_NONE) Problems.Add(0, FString::Printf(TEXT("body '%s': %s has no such bone"), *Bone, *Mesh->GetName()));
			}
			if (B->TryGetStringField(TEXT("physics"), Physics))
			{
				Plan.bHasPhysics = true;
				if (!ParsePhysicsType(Physics, Plan.Physics)) Problems.Add(0, FString::Printf(TEXT("body '%s': physics must be Default, Kinematic or Simulated"), *Bone));
			}
			Plan.bHasMass = B->TryGetNumberField(TEXT("massScale"), Plan.MassScale);
			if (Plan.bHasMass && Plan.MassScale <= 0) Problems.Add(0, FString::Printf(TEXT("body '%s': massScale must be above 0"), *Bone));
			const TArray<TSharedPtr<FJsonValue>>* ShapesJson = nullptr;
			if (B->TryGetArrayField(TEXT("shapes"), ShapesJson))
			{
				Plan.bHasShapes = true;
				if (ShapesJson->Num() == 0) Problems.Add(0, FString::Printf(TEXT("body '%s': needs at least one shape (or remove the body)"), *Bone));
				for (const TSharedPtr<FJsonValue>& ShapeValue : *ShapesJson)
				{
					const TSharedPtr<FJsonObject> S = ShapeValue->AsObject();
					FShapePlan Shape;
					if (!S.IsValid() || !S->TryGetStringField(TEXT("type"), Shape.Type) || !(Shape.Type == TEXT("sphere") || Shape.Type == TEXT("box") || Shape.Type == TEXT("capsule")))
					{
						Problems.Add(0, FString::Printf(TEXT("body '%s': a shape needs type sphere, box or capsule"), *Bone));
						continue;
					}
					ReadVec(S, TEXT("center"), Shape.Center);
					ReadVec(S, TEXT("rotation"), Shape.RotationVec);
					ReadVec(S, TEXT("size"), Shape.Size);
					S->TryGetNumberField(TEXT("radius"), Shape.Radius);
					S->TryGetNumberField(TEXT("length"), Shape.Length);
					if (Shape.Radius <= 0 || Shape.Length < 0 || Shape.Size.GetMin() <= 0) Problems.Add(0, FString::Printf(TEXT("body '%s': shape sizes must be above 0"), *Bone));
					Plan.Shapes.Add(Shape);
				}
			}
			BodyPlans.Add(Plan);
		}
	}
	TArray<FConstraintPlan> ConstraintPlans;
	const TArray<TSharedPtr<FJsonValue>>* ConstraintsJson = nullptr;
	if (Json->TryGetArrayField(TEXT("constraints"), ConstraintsJson))
	{
		for (const TSharedPtr<FJsonValue>& Value : *ConstraintsJson)
		{
			const TSharedPtr<FJsonObject> C = Value->AsObject();
			FString Child;
			if (!C.IsValid() || !C->TryGetStringField(TEXT("child"), Child)) { Problems.Add(0, TEXT("a constraint has no child bone")); continue; }
			FConstraintPlan Plan;
			for (int32 i = 0; i < Asset->ConstraintSetup.Num(); ++i)
			{
				const FConstraintInstance& I = Asset->ConstraintSetup[i]->DefaultInstance;
				if (I.ConstraintBone1 == FName(*Child) || I.JointName == FName(*Child)) { Plan.Index = i; break; }
			}
			if (Plan.Index == INDEX_NONE) { Problems.Add(0, FString::Printf(TEXT("constraint '%s': no constraint has that child bone or name"), *Child)); continue; }
			if (!ParseLimit(C, TEXT("swing1"), Plan.bSwing1, Plan.Swing1Motion, Plan.Swing1) || !ParseLimit(C, TEXT("swing2"), Plan.bSwing2, Plan.Swing2Motion, Plan.Swing2)
				|| !ParseLimit(C, TEXT("twist"), Plan.bTwist, Plan.TwistMotion, Plan.Twist))
			{
				Problems.Add(0, FString::Printf(TEXT("constraint '%s': a limit is \"free\", \"locked\" or an angle from 0 to 180"), *Child));
			}
			ConstraintPlans.Add(Plan);
		}
	}
	if (BodyPlans.Num() == 0 && ConstraintPlans.Num() == 0 && !Problems.Any()) return MakeErrorJson(TEXT("write needs bodies or constraints"));

	bool bSaved = false;
	if (!Problems.Any() && !bDryRun)
	{
		Asset->Modify();
		for (const FConstraintPlan& Plan : ConstraintPlans)
		{
			UPhysicsConstraintTemplate* Template = Asset->ConstraintSetup[Plan.Index];
			Template->Modify();
			FConstraintInstance& I = Template->DefaultInstance;
			if (Plan.bSwing1) I.SetAngularSwing1Limit(Plan.Swing1Motion, Plan.Swing1Motion == ACM_Limited ? Plan.Swing1 : I.GetAngularSwing1Limit());
			if (Plan.bSwing2) I.SetAngularSwing2Limit(Plan.Swing2Motion, Plan.Swing2Motion == ACM_Limited ? Plan.Swing2 : I.GetAngularSwing2Limit());
			if (Plan.bTwist) I.SetAngularTwistLimit(Plan.TwistMotion, Plan.TwistMotion == ACM_Limited ? Plan.Twist : I.GetAngularTwistLimit());
			// The asset keeps the limits a second time as its default profile, which is what gets applied at play time.
			Template->SetDefaultProfile(I);
		}
		for (const FBodyPlan& Plan : BodyPlans)
		{
			int32 Index = Asset->FindBodyIndex(Plan.Bone);
			if (Plan.bRemove)
			{
				FPhysicsAssetUtils::DestroyBody(Asset, Index);
				continue;
			}
			if (Index == INDEX_NONE) Index = FPhysicsAssetUtils::CreateNewBody(Asset, Plan.Bone, FPhysAssetCreateParams());
			if (!Asset->SkeletalBodySetups.IsValidIndex(Index)) { Problems.Add(0, FString::Printf(TEXT("body '%s' could not be made"), *Plan.Bone.ToString())); continue; }
			USkeletalBodySetup* Setup = Asset->SkeletalBodySetups[Index];
			Setup->Modify();
			if (Plan.bHasPhysics) Setup->PhysicsType = Plan.Physics;
			if (Plan.bHasMass) Setup->DefaultInstance.MassScale = static_cast<float>(Plan.MassScale);
			if (Plan.bHasShapes)
			{
				Setup->AggGeom.EmptyElements();
				for (const FShapePlan& Shape : Plan.Shapes)
				{
					const FRotator Rotation(Shape.RotationVec.X, Shape.RotationVec.Y, Shape.RotationVec.Z);
					if (Shape.Type == TEXT("sphere"))
					{
						FKSphereElem E(static_cast<float>(Shape.Radius));
						E.Center = Shape.Center;
						Setup->AggGeom.SphereElems.Add(E);
					}
					else if (Shape.Type == TEXT("box"))
					{
						FKBoxElem E(Shape.Size.X, Shape.Size.Y, Shape.Size.Z);
						E.Center = Shape.Center;
						E.Rotation = Rotation;
						Setup->AggGeom.BoxElems.Add(E);
					}
					else
					{
						FKSphylElem E(static_cast<float>(Shape.Radius), static_cast<float>(Shape.Length));
						E.Center = Shape.Center;
						E.Rotation = Rotation;
						Setup->AggGeom.SphylElems.Add(E);
					}
				}
				Setup->InvalidatePhysicsData();
				Setup->CreatePhysicsMeshes();
			}
		}
		Asset->UpdateBodySetupIndexMap();
		Asset->UpdateBoundsBodiesArray();
		Asset->RefreshPhysicsAssetChange();
		Asset->MarkPackageDirty();
		bSaved = SaveGenericPackage(Asset);
	}
	TSharedRef<FJsonObject> Result = DescribePhysicsAsset(Asset);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (bDryRun || bSaved));
	return JsonToString(Result);
}

// ============================================================
// POST /api/pie-input  { action, mode: tap|hold|release|read, value: [x,y,z] }
// Presses an Enhanced Input action in the running game and tells what the game reads for it.
// CLAUDE-NOTE: in C++ because Python cannot fill an FInputActionValue (hold) nor read one back.
// ============================================================
FString FBlueprintMCPServer::HandlePieInput(const FString& Body)
{
	using namespace BPMCPPack5;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, Mode = TEXT("tap");
	if (!Json->TryGetStringField(TEXT("action"), Path) || Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: action"));
	Json->TryGetStringField(TEXT("mode"), Mode);
	UWorld* World = GEditor ? GEditor->PlayWorld.Get() : nullptr;
	if (!World) return MakeErrorJson(TEXT("The game is not running. Start it with start_pie first."));
	const UInputAction* Action = Load<UInputAction>(Path);
	if (!Action) return MakeErrorJson(FString::Printf(TEXT("'%s' is not an Input Action"), *Path));
	APlayerController* Controller = World->GetFirstPlayerController();
	const UEnhancedPlayerInput* Input = Controller ? Cast<UEnhancedPlayerInput>(Controller->PlayerInput) : nullptr;
	UEnhancedInputLocalPlayerSubsystem* Subsystem = Controller ? ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Controller->GetLocalPlayer()) : nullptr;
	if (!Input || !Subsystem) return MakeErrorJson(TEXT("The running game has no local player with Enhanced Input"));
	FVector Value(1, 0, 0);
	ReadVec(Json, TEXT("value"), Value);
	if (Mode == TEXT("tap")) Subsystem->InjectInputVectorForAction(Action, Value, {}, {});
	else if (Mode == TEXT("hold")) Subsystem->StartContinuousInputInjectionForAction(Action, FInputActionValue(Action->ValueType, Value), {}, {});
	else if (Mode == TEXT("release")) Subsystem->StopContinuousInputInjectionForAction(Action);
	else if (Mode != TEXT("read")) return MakeErrorJson(TEXT("mode must be tap, hold, release or read"));
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("action"), Action->GetName());
	Result->SetStringField(TEXT("mode"), Mode);
	Result->SetStringField(TEXT("valueType"), StaticEnum<EInputActionValueType>()->GetNameStringByValue(static_cast<int64>(Action->ValueType)));
	Result->SetArrayField(TEXT("sent"), Vec(Value));
	Result->SetArrayField(TEXT("value"), Vec(Input->GetActionValue(Action).Get<FVector>()));
	if (const APawn* Pawn = Controller->GetPawn())
	{
		Result->SetStringField(TEXT("pawn"), Pawn->GetName());
		Result->SetArrayField(TEXT("pawnLocation"), Vec(Pawn->GetActorLocation()));
	}
	return JsonToString(Result);
}
