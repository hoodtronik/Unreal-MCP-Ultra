#include "BlueprintMCPServer.h"
#include "BlueprintMCPAssetEdit.h"
#include "BlueprintMCPPropertyText.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraph/EdGraphPin.h"
#include "Editor.h"
#include "Engine/Texture.h"
#include "Engine/TextureRenderTarget2D.h"
#include "EngineUtils.h"
#include "EnvironmentQuery/EnvQuery.h"
#include "EnvironmentQuery/EnvQueryGenerator.h"
#include "EnvironmentQuery/EnvQueryManager.h"
#include "EnvironmentQuery/EnvQueryOption.h"
#include "EnvironmentQuery/EnvQueryTest.h"
#include "GameFramework/Actor.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Misc/Paths.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "TextureResource.h"
#include "UserDefinedStructure/UserDefinedStructEditorData.h"

// ============================================================
// Pack 6: editing user-defined structs, reading texture pixels, and Environment Queries (EQS) as an outline.
// (Gameplay abilities and gameplay cues are in BlueprintMCPHandlers_GameSystems.cpp, next to the effects.)
// ============================================================

namespace BPMCPPack6
{
	using namespace BPMCPAssetEdit;
	using namespace BPMCPPropertyText;

	TSharedRef<FJsonValueArray> Vec4(const double V[4])
	{
		FJsonValues Out;
		for (int32 i = 0; i < 4; ++i) Out.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V[i] * 10000.0) / 10000.0));
		return MakeShared<FJsonValueArray>(Out);
	}

	FString Text(const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value.IsValid()) return FString();
		if (Value->Type == EJson::Boolean) return Value->AsBool() ? TEXT("True") : TEXT("False");
		if (Value->Type == EJson::Number)
		{
			// 7, not 7.0: an int member refuses the second.
			const double N = Value->AsNumber();
			return N == FMath::RoundToDouble(N) && FMath::Abs(N) < 1e15 ? FString::Printf(TEXT("%lld"), static_cast<int64>(N)) : FString::SanitizeFloat(N);
		}
		return Value->AsString();
	}

	// ---------- structs ----------

	/** bool, int, float, string, Vector, Array of Name... the way the struct editor shows the type. */
	FString TypeOf(const FStructVariableDescription& Var)
	{
		FString Type = Var.Category.ToString();
		if (Var.Category == TEXT("real")) Type = Var.SubCategory.IsNone() ? TEXT("float") : Var.SubCategory.ToString();
		else if (const UObject* Of = Var.SubCategoryObject.Get()) Type = Of->GetName();
		else if (!Var.SubCategoryObject.IsNull()) Type = Var.SubCategoryObject.GetAssetName();
		if (Var.ContainerType == EPinContainerType::Array) return TEXT("Array of ") + Type;
		if (Var.ContainerType == EPinContainerType::Set) return TEXT("Set of ") + Type;
		if (Var.ContainerType == EPinContainerType::Map) return TEXT("Map of ") + Type;
		return Type;
	}

	FJsonValues Members(const UUserDefinedStruct* Struct)
	{
		FJsonValues Out;
		for (const FStructVariableDescription& Var : FStructureEditorUtils::GetVarDesc(Struct))
		{
			TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
			M->SetStringField(TEXT("name"), Var.FriendlyName);
			M->SetStringField(TEXT("type"), TypeOf(Var));
			M->SetStringField(TEXT("default"), Var.DefaultValue);
			if (!Var.ToolTip.IsEmpty()) M->SetStringField(TEXT("tooltip"), Var.ToolTip);
			Out.Add(MakeShared<FJsonValueObject>(M));
		}
		return Out;
	}

	/** Whether Value can be read as a value of Prop: tried on a scratch value of that type. */
	bool Readable(const FProperty* Prop, const FString& Value)
	{
		// A float reads "lots" as 0 without complaint: numbers are checked as numbers.
		const FNumericProperty* Number = CastField<FNumericProperty>(Prop);
		if (Number && !Number->IsEnum() && !Value.TrimStartAndEnd().IsNumeric()) return false;
		void* Buffer = FMemory::Malloc(Prop->GetSize(), Prop->GetMinAlignment());
		Prop->InitializeValue(Buffer);
		const bool bOk = Prop->ImportText_Direct(*Value, Buffer, nullptr, PPF_None) != nullptr;
		Prop->DestroyValue(Buffer);
		FMemory::Free(Buffer);
		return bOk;
	}

	// ---------- texture pixels ----------

	struct FPixels
	{
		FImage Image;   // BGRA8 (stored values, 0-255) or RGBA32F (linear floats)
		bool b8Bit = false;
		void Get(int32 X, int32 Y, double Out[4]) const
		{
			const int64 i = int64(Y) * Image.SizeX + X;
			if (b8Bit)
			{
				const FColor C = Image.AsBGRA8()[i];
				Out[0] = C.R; Out[1] = C.G; Out[2] = C.B; Out[3] = C.A;
			}
			else
			{
				const FLinearColor C = Image.AsRGBA32F()[i];
				Out[0] = C.R; Out[1] = C.G; Out[2] = C.B; Out[3] = C.A;
			}
		}
	};

	// ---------- environment queries ----------

	const TCHAR* GeneratorPrefixes[] = { TEXT("EnvQueryGenerator_") };
	const TCHAR* TestPrefixes[] = { TEXT("EnvQueryTest_") };

	/**
	 * Settings like GridSize or FloatValueMin are AI data provider values: a default that a query parameter may replace.
	 * They hold an object of their own, so the shared property text leaves them out; here they are read and written by
	 * their default value. Returns the DefaultValue member, or null when Prop is not one.
	 */
	FProperty* ProviderDefault(const FProperty* Prop)
	{
		const FStructProperty* Struct = CastField<FStructProperty>(Prop);
		if (!Struct || !FindFProperty<FProperty>(Struct->Struct, TEXT("DataBinding"))) return nullptr;
		return FindFProperty<FProperty>(Struct->Struct, TEXT("DefaultValue"));
	}

	FString ProviderNames(const UClass* Class)
	{
		TArray<FString> Names;
		for (TFieldIterator<FProperty> It(Class); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_Edit) && !It->HasAnyPropertyFlags(CPF_EditConst | CPF_Deprecated) && ProviderDefault(*It)) Names.Add(It->GetAuthoredName());
		}
		return FString::Join(Names, TEXT(", "));
	}

	/** Writes the data provider values of Props into Node; returns the other props for ImportProps. */
	TSharedPtr<FJsonObject> WriteProviders(UObject* Node, const TSharedPtr<FJsonObject>& Props, int32 At, FProblems& Problems)
	{
		TSharedPtr<FJsonObject> Rest = MakeShared<FJsonObject>();
		for (const auto& Pair : Props->Values)
		{
			const FString Key(*Pair.Key);
			FProperty* Prop = FindFProperty<FProperty>(Node->GetClass(), *Key);
			FProperty* Default = Prop ? ProviderDefault(Prop) : nullptr;
			if (!Default) { Rest->SetField(Key, Pair.Value); continue; }
			FString Value = Text(Pair.Value).TrimStartAndEnd();
			// (DefaultValue=600) as Unreal writes the struct, or just 600.
			if (Value.StartsWith(TEXT("(")) && !FParse::Value(*Value, TEXT("DefaultValue="), Value)) { Problems.Add(At, FString::Printf(TEXT("%s: give a value, e.g. %s=500"), *Key, *Key)); continue; }
			Value.RemoveFromEnd(TEXT(")"));
			void* Address = Default->ContainerPtrToValuePtr<void>(Prop->ContainerPtrToValuePtr<void>(Node));
			if (!Readable(Default, Value) || !Default->ImportText_Direct(*Value, Address, Node, PPF_None)) Problems.Add(At, FString::Printf(TEXT("%s: '%s' is not a %s"), *Key, *Value, *Default->GetCPPType()));
		}
		return Rest;
	}

	TSharedRef<FJsonObject> Line(int32 Depth, const TCHAR* Kind, const UObject* Node, TConstArrayView<const TCHAR*> Prefixes)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetNumberField(TEXT("depth"), Depth);
		Out->SetStringField(TEXT("kind"), Kind);
		Out->SetStringField(TEXT("class"), ClassLabel(Node->GetClass(), Prefixes));
		TSharedRef<FJsonObject> Props = ExportProps(Node, EScope::Template);
		const UObject* Defaults = Node->GetClass()->GetDefaultObject();
		for (TFieldIterator<FProperty> It(Node->GetClass()); It; ++It)
		{
			const FProperty* Default = ProviderDefault(*It);
			if (!Default || !It->HasAnyPropertyFlags(CPF_Edit)) continue;
			const void* Mine = Default->ContainerPtrToValuePtr<void>(It->ContainerPtrToValuePtr<void>(Node));
			const void* Theirs = Default->ContainerPtrToValuePtr<void>(It->ContainerPtrToValuePtr<void>(Defaults));
			if (Default->Identical(Mine, Theirs)) continue;
			FString Value;
			Default->ExportText_Direct(Value, Mine, nullptr, nullptr, PPF_None);
			if (Value.Contains(TEXT("."))) { while (Value.EndsWith(TEXT("0"))) Value.LeftChopInline(1); Value.RemoveFromEnd(TEXT(".")); }
			Props->SetStringField(It->GetAuthoredName(), Value);
		}
		Out->SetObjectField(TEXT("props"), Props);
		return Out;
	}

	FJsonValues ReadQuery(const UEnvQuery* Query)
	{
		FJsonValues Out;
		for (const UEnvQueryOption* Option : Query->GetOptions())
		{
			if (!Option || !Option->Generator) continue;
			Out.Add(MakeShared<FJsonValueObject>(Line(0, TEXT("node"), Option->Generator, GeneratorPrefixes)));
			TArray<UEnvQueryTest*> Tests = Option->Tests;
			Tests.RemoveAll([](const UEnvQueryTest* T) { return T == nullptr; });
			Tests.StableSort([](const UEnvQueryTest& A, const UEnvQueryTest& B) { return A.TestOrder < B.TestOrder; });
			for (const UEnvQueryTest* Test : Tests) Out.Add(MakeShared<FJsonValueObject>(Line(1, TEXT("test"), Test, TestPrefixes)));
		}
		return Out;
	}

	/**
	 * The options of the outline, made inside Outer (the query, or a throwaway to try it on). Like the EQS editor does it,
	 * options, generators and tests all live directly inside the query.
	 */
	TArray<UEnvQueryOption*> Build(UObject* Outer, const FJsonValues& Lines, FProblems& Problems)
	{
		TArray<UEnvQueryOption*> Options;
		TMap<int32, UEnvQueryOption*> ByIndex;
		TSet<int32> Refused;   // generators that could not be made: their tests are not reported again
		for (int32 i = 0; i < Lines.Num(); ++i)
		{
			const TSharedPtr<FJsonObject> L = Lines[i]->AsObject();
			if (!L.IsValid()) continue;
			const int32 At = static_cast<int32>(L->GetNumberField(TEXT("line")));
			const int32 Parent = L->HasField(TEXT("parent")) ? static_cast<int32>(L->GetNumberField(TEXT("parent"))) : -1;
			const FString Kind = L->GetStringField(TEXT("kind")), Label = L->GetStringField(TEXT("class"));
			const TSharedPtr<FJsonObject>* Props = nullptr;
			L->TryGetObjectField(TEXT("props"), Props);
			if (Parent < 0)
			{
				if (Kind != TEXT("node")) { Problems.Add(At, TEXT("a top line is a generator (SimpleGrid, Donut, ActorsOfClass...); tests go indented under one")); continue; }
				UClass* Class = FindClass(Label, UEnvQueryGenerator::StaticClass(), GeneratorPrefixes);
				if (!Class || Class->HasAnyClassFlags(CLASS_Abstract)) { Problems.Add(At, FString::Printf(TEXT("'%s' is not a generator. eqs(action=\"nodes\") lists them"), *Label)); Refused.Add(i); continue; }
				UEnvQueryOption* Option = NewObject<UEnvQueryOption>(Outer, NAME_None, RF_Transactional);
				Option->Generator = NewObject<UEnvQueryGenerator>(Outer, Class, NAME_None, RF_Transactional);
				const FString Why = Props ? ImportProps(Option->Generator, WriteProviders(Option->Generator, *Props, At, Problems), /*bReplace=*/false, EScope::Template) : FString();
				if (!Why.IsEmpty()) Problems.Add(At, Why);
				Options.Add(Option);
				ByIndex.Add(i, Option);
				continue;
			}
			if (Refused.Contains(Parent)) continue;
			UEnvQueryOption** Option = ByIndex.Find(Parent);
			if (Kind != TEXT("test") || !Option) { Problems.Add(At, TEXT("only `test` lines go under a generator, one level deep")); continue; }
			UClass* Class = FindClass(Label, UEnvQueryTest::StaticClass(), TestPrefixes);
			if (!Class || Class->HasAnyClassFlags(CLASS_Abstract)) { Problems.Add(At, FString::Printf(TEXT("'%s' is not a test. eqs(action=\"nodes\") lists them"), *Label)); continue; }
			UEnvQueryTest* Test = NewObject<UEnvQueryTest>(Outer, Class, NAME_None, RF_Transactional);
			const FString Why = Props ? ImportProps(Test, WriteProviders(Test, *Props, At, Problems), /*bReplace=*/false, EScope::Template) : FString();
			if (!Why.IsEmpty()) Problems.Add(At, Why);
			Test->TestOrder = (*Option)->Tests.Num();
			(*Option)->Tests.Add(Test);
		}
		if (!Problems.Any() && Options.Num() == 0) Problems.Add(0, TEXT("the outline has no generator"));
		for (const UEnvQueryOption* Option : Options)
		{
			for (const UEnvQueryTest* Test : Option->Tests)
			{
				// A test that cannot take the generator's items fails at run time with no hint: say it here.
				if (Option->Generator->ItemType && !Test->IsSupportedItem(Option->Generator->ItemType))
				{
					Problems.Add(0, FString::Printf(TEXT("%s cannot test the items of %s (%s)"), *ClassLabel(Test->GetClass(), TestPrefixes),
						*ClassLabel(Option->Generator->GetClass(), GeneratorPrefixes), *Option->Generator->ItemType->GetName()));
				}
			}
		}
		return Options;
	}

	// CLAUDE-NOTE (2026-12-11): the EQS manager keeps a prepared copy of each query it has run, found by the query's
	// name, for as long as the world lives; a query rewritten since then would still run as it was. The cache is
	// protected, so it is reached through a member pointer taken in a class that derives from the manager (never made).
	struct FEqsCacheAccess : public UEnvQueryManager
	{
		static TArray<FEnvQueryInstanceCache> UEnvQueryManager::* Cache() { return &FEqsCacheAccess::InstanceCache; }
	};

	void ForgetPrepared(UEnvQueryManager* Manager, const UEnvQuery* Query)
	{
		const FString Name = Query->GetFullName();
		(Manager->*FEqsCacheAccess::Cache()).RemoveAll([&Name](const FEnvQueryInstanceCache& Entry) { return Entry.AssetName == Name; });
	}

	AActor* FindActor(UWorld* World, const FString& Name)
	{
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->GetActorLabel() == Name || It->GetName() == Name) return *It;
		}
		return nullptr;
	}
}

// ============================================================
// POST /api/edit-struct  { path, rename{Old:New}, order[names], defaults{Name:value}, tooltips{Name:text}, dryRun }
// Reads when nothing is to change. All or nothing: everything is checked before the struct is touched.
// CLAUDE-NOTE: member types are not changed here on purpose. A type change rebuilds every Blueprint that uses the
// struct and can cut wires silently (docs: the 2025-02 struct-rebuild incident); remove_struct_property +
// add_struct_property make that step visible instead.
// ============================================================
FString FBlueprintMCPServer::HandleEditStruct(const FString& Body)
{
	using namespace BPMCPPack6;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path;
	bool bDryRun = false;
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	UUserDefinedStruct* Struct = Load<UUserDefinedStruct>(Path);
	if (!Struct) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a user-defined struct"), *Path));

	const TSharedPtr<FJsonObject>* Rename = nullptr;
	const TSharedPtr<FJsonObject>* Defaults = nullptr;
	const TSharedPtr<FJsonObject>* Tooltips = nullptr;
	const FJsonValues* Order = nullptr;
	Json->TryGetObjectField(TEXT("rename"), Rename);
	Json->TryGetObjectField(TEXT("defaults"), Defaults);
	Json->TryGetObjectField(TEXT("tooltips"), Tooltips);
	Json->TryGetArrayField(TEXT("order"), Order);
	const bool bWrite = Rename || Defaults || Tooltips || Order;

	// Members by their name after the renames.
	TArray<FString> Names;
	TArray<FGuid> Guids;
	for (const FStructVariableDescription& Var : FStructureEditorUtils::GetVarDesc(Struct))
	{
		Names.Add(Var.FriendlyName);
		Guids.Add(Var.VarGuid);
	}
	FProblems Problems;
	TArray<FString> NewNames = Names;
	if (Rename)
	{
		for (const auto& Pair : (*Rename)->Values)
		{
			const FString Old(*Pair.Key), New = Text(Pair.Value).TrimStartAndEnd();
			const int32 At = Names.IndexOfByKey(Old);
			if (At == INDEX_NONE) Problems.Add(0, FString::Printf(TEXT("rename: there is no member '%s'. It has: %s"), *Old, *FString::Join(Names, TEXT(", "))));
			else if (New.IsEmpty()) Problems.Add(0, FString::Printf(TEXT("rename: '%s' needs a new name"), *Old));
			else NewNames[At] = New;
		}
	}
	for (int32 i = 0; i < NewNames.Num(); ++i)
	{
		for (int32 j = i + 1; j < NewNames.Num(); ++j) if (NewNames[i] == NewNames[j]) Problems.Add(0, FString::Printf(TEXT("two members would be called '%s'"), *NewNames[i]));
	}
	auto IndexOf = [&](const FString& Name, const TCHAR* What) -> int32
	{
		const int32 At = NewNames.IndexOfByKey(Name);
		if (At == INDEX_NONE) Problems.Add(0, FString::Printf(TEXT("%s: there is no member '%s' (after renames). Members: %s"), What, *Name, *FString::Join(NewNames, TEXT(", "))));
		return At;
	};
	TArray<int32> NewOrder;
	if (Order)
	{
		for (const TSharedPtr<FJsonValue>& V : *Order)
		{
			const int32 At = IndexOf(V->AsString(), TEXT("order"));
			if (At != INDEX_NONE && NewOrder.Contains(At)) Problems.Add(0, FString::Printf(TEXT("order: '%s' is there twice"), *V->AsString()));
			else if (At != INDEX_NONE) NewOrder.Add(At);
		}
		if (!Problems.Any() && NewOrder.Num() != NewNames.Num())
		{
			TArray<FString> Missing;
			for (int32 i = 0; i < NewNames.Num(); ++i) if (!NewOrder.Contains(i)) Missing.Add(NewNames[i]);
			Problems.Add(0, FString::Printf(TEXT("order must name every member; it leaves out %s"), *FString::Join(Missing, TEXT(", "))));
		}
	}
	TArray<TPair<int32, FString>> NewDefaults, NewTooltips;
	if (Defaults)
	{
		for (const auto& Pair : (*Defaults)->Values)
		{
			const int32 At = IndexOf(FString(*Pair.Key), TEXT("defaults"));
			if (At == INDEX_NONE) continue;
			const FString Value = Text(Pair.Value);
			const FProperty* Prop = FStructureEditorUtils::GetPropertyByGuid(Struct, Guids[At]);
			if (Prop && !Readable(Prop, Value))
			{
				Problems.Add(0, FString::Printf(TEXT("defaults: '%s' is not a value of %s (%s). Write it the way edit_struct reads it"), *Value, *NewNames[At], *Prop->GetCPPType()));
			}
			else NewDefaults.Emplace(At, Value);
		}
	}
	if (Tooltips)
	{
		for (const auto& Pair : (*Tooltips)->Values)
		{
			const int32 At = IndexOf(FString(*Pair.Key), TEXT("tooltips"));
			if (At != INDEX_NONE) NewTooltips.Emplace(At, Text(Pair.Value));
		}
	}

	bool bSaved = false;
	if (bWrite && !Problems.Any() && !bDryRun)
	{
		for (int32 i = 0; i < Names.Num(); ++i)
		{
			if (NewNames[i] != Names[i] && !FStructureEditorUtils::RenameVariable(Struct, Guids[i], NewNames[i])) Problems.Add(0, FString::Printf(TEXT("Unreal refused the name '%s'"), *NewNames[i]));
		}
		for (const TPair<int32, FString>& D : NewDefaults)
		{
			if (!FStructureEditorUtils::ChangeVariableDefaultValue(Struct, Guids[D.Key], D.Value))
			{
				// It refuses a value that is already the default too: only a real difference is a problem.
				const FStructVariableDescription* Var = FStructureEditorUtils::GetVarDescByGuid(Struct, Guids[D.Key]);
				const FProperty* Prop = FStructureEditorUtils::GetPropertyByGuid(Struct, Guids[D.Key]);
				if (Var && Prop && !Readable(Prop, Var->DefaultValue)) Problems.Add(0, FString::Printf(TEXT("Unreal refused the default of %s"), *NewNames[D.Key]));
			}
		}
		for (const TPair<int32, FString>& T : NewTooltips) FStructureEditorUtils::ChangeVariableTooltip(Struct, Guids[T.Key], T.Value);
		// Each member right below the one before it: the whole list then stands in that order.
		for (int32 i = 1; i < NewOrder.Num(); ++i)
		{
			if (FStructureEditorUtils::CanMoveVariable(Struct, Guids[NewOrder[i]], Guids[NewOrder[i - 1]], FStructureEditorUtils::PositionBelow))
			{
				FStructureEditorUtils::MoveVariable(Struct, Guids[NewOrder[i]], Guids[NewOrder[i - 1]], FStructureEditorUtils::PositionBelow);
			}
		}
		bSaved = SaveGenericPackage(Struct);
		// Read back: the names in the order asked for.
		TArray<FString> Now;
		for (const FStructVariableDescription& Var : FStructureEditorUtils::GetVarDesc(Struct)) Now.Add(Var.FriendlyName);
		if (NewOrder.Num())
		{
			for (int32 i = 0; i < NewOrder.Num(); ++i) if (!Now.IsValidIndex(i) || Now[i] != NewNames[NewOrder[i]]) { Problems.Add(0, FString::Printf(TEXT("the order reads back as %s"), *FString::Join(Now, TEXT(", ")))); break; }
		}
	}
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: edit_struct '%s'%s: %d problems"), *Path, bWrite ? TEXT(" (write)") : TEXT(""), Problems.Items.Num());
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("path"), Path);
	Result->SetArrayField(TEXT("members"), Members(Struct));
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (!bWrite || bDryRun || bSaved));
	return JsonToString(Result);
}

// ============================================================
// POST /api/texture-pixels  { path, points[[x,y]], uv, region{x,y,w,h}, exportPng }
// Pixel values of a texture's source image (what was imported, before compression) or of a render target.
// ============================================================
FString FBlueprintMCPServer::HandleTexturePixels(const FString& Body)
{
	using namespace BPMCPPack6;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, Export;
	bool bUV = false;
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetStringField(TEXT("exportPng"), Export);
	Json->TryGetBoolField(TEXT("uv"), bUV);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	UTexture* Texture = Load<UTexture>(Path);
	if (!Texture) return MakeErrorJson(FString::Printf(TEXT("'%s' is not a texture"), *Path));

	FImage Source;
	FString From;
	if (UTextureRenderTarget2D* Target = Cast<UTextureRenderTarget2D>(Texture))
	{
		FTextureRenderTargetResource* Resource = Target->GameThread_GetRenderTargetResource();
		TArray<FLinearColor> Colors;
		if (!Resource || !Resource->ReadLinearColorPixels(Colors) || Colors.Num() != Target->SizeX * Target->SizeY) return MakeErrorJson(TEXT("The render target could not be read back"));
		Source.Init(Target->SizeX, Target->SizeY, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		FMemory::Memcpy(Source.RawData.GetData(), Colors.GetData(), Colors.Num() * sizeof(FLinearColor));
		From = TEXT("render target");
	}
	else if (Texture->Source.IsValid() && Texture->Source.GetMipImage(Source, 0, 0, 0)) From = TEXT("source image");
	else return MakeErrorJson(TEXT("This texture has no source image to read (made at run time, or cooked)"));

	FPixels Px;
	Px.b8Bit = Source.Format == ERawImageFormat::BGRA8 || Source.Format == ERawImageFormat::G8;
	Source.CopyTo(Px.Image, Px.b8Bit ? ERawImageFormat::BGRA8 : ERawImageFormat::RGBA32F, Px.b8Bit ? Source.GammaSpace : EGammaSpace::Linear);
	const int32 W = Px.Image.SizeX, H = Px.Image.SizeY;

	FProblems Problems;
	FJsonValues Samples;
	const FJsonValues* Points = nullptr;
	if (Json->TryGetArrayField(TEXT("points"), Points))
	{
		for (const TSharedPtr<FJsonValue>& P : *Points)
		{
			const FJsonValues& XY = P->AsArray();
			if (XY.Num() < 2) { Problems.Add(0, TEXT("a point is [x, y]")); continue; }
			const double U = XY[0]->AsNumber(), V = XY[1]->AsNumber();
			const int32 X = bUV ? FMath::RoundToInt(U * (W - 1)) : FMath::FloorToInt(U), Y = bUV ? FMath::RoundToInt(V * (H - 1)) : FMath::FloorToInt(V);
			if (X < 0 || Y < 0 || X >= W || Y >= H) { Problems.Add(0, FString::Printf(TEXT("(%s, %s) is outside the %dx%d image"), *FString::SanitizeFloat(U), *FString::SanitizeFloat(V), W, H)); continue; }
			double C[4];
			Px.Get(X, Y, C);
			TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
			S->SetNumberField(TEXT("x"), X);
			S->SetNumberField(TEXT("y"), Y);
			S->SetField(TEXT("value"), Vec4(C));
			Samples.Add(MakeShared<FJsonValueObject>(S));
		}
	}

	// Statistics of a region (the whole image unless given).
	int32 RX = 0, RY = 0, RW = W, RH = H;
	const TSharedPtr<FJsonObject>* Region = nullptr;
	if (Json->TryGetObjectField(TEXT("region"), Region))
	{
		RX = (*Region)->GetIntegerField(TEXT("x")); RY = (*Region)->GetIntegerField(TEXT("y"));
		RW = (*Region)->HasField(TEXT("w")) ? (*Region)->GetIntegerField(TEXT("w")) : W - RX;
		RH = (*Region)->HasField(TEXT("h")) ? (*Region)->GetIntegerField(TEXT("h")) : H - RY;
		if (RX < 0 || RY < 0 || RW < 1 || RH < 1 || RX + RW > W || RY + RH > H) Problems.Add(0, FString::Printf(TEXT("the region does not fit in the %dx%d image"), W, H));
	}
	TSharedRef<FJsonObject> Stats = MakeShared<FJsonObject>();
	if (!Problems.Any())
	{
		double Min[4] = { DBL_MAX, DBL_MAX, DBL_MAX, DBL_MAX }, Max[4] = { -DBL_MAX, -DBL_MAX, -DBL_MAX, -DBL_MAX }, Sum[4] = { 0, 0, 0, 0 };
		for (int32 Y = RY; Y < RY + RH; ++Y)
		{
			for (int32 X = RX; X < RX + RW; ++X)
			{
				double C[4];
				Px.Get(X, Y, C);
				for (int32 c = 0; c < 4; ++c) { Min[c] = FMath::Min(Min[c], C[c]); Max[c] = FMath::Max(Max[c], C[c]); Sum[c] += C[c]; }
			}
		}
		const double N = double(RW) * RH;
		double Mean[4];
		for (int32 c = 0; c < 4; ++c) Mean[c] = Sum[c] / N;
		Stats->SetField(TEXT("min"), Vec4(Min));
		Stats->SetField(TEXT("max"), Vec4(Max));
		Stats->SetField(TEXT("mean"), Vec4(Mean));
		Stats->SetStringField(TEXT("region"), FString::Printf(TEXT("%d,%d %dx%d"), RX, RY, RW, RH));
	}

	FString Exported;
	if (!Export.IsEmpty() && !Problems.Any())
	{
		if (FPaths::IsRelative(Export)) Problems.Add(0, TEXT("exportPng needs a full file path"));
		else
		{
			// CLAUDE-NOTE: written from the 8-bit or float copy, so an HDR source becomes a clamped 8-bit PNG; a .exr
			// file name keeps the floats.
			FPaths::NormalizeFilename(Export);
			if (FImageUtils::SaveImageByExtension(*Export, Px.Image)) Exported = Export;
			else Problems.Add(0, FString::Printf(TEXT("could not write '%s'"), *Export));
		}
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("path"), Path);
	Result->SetStringField(TEXT("from"), From);
	Result->SetNumberField(TEXT("width"), W);
	Result->SetNumberField(TEXT("height"), H);
	Result->SetStringField(TEXT("format"), ERawImageFormat::GetName(Source.Format));
	Result->SetBoolField(TEXT("srgb"), Texture->SRGB);
	Result->SetStringField(TEXT("values"), Px.b8Bit ? TEXT("0-255 as stored") : TEXT("linear floats"));
	Result->SetArrayField(TEXT("samples"), Samples);
	Result->SetObjectField(TEXT("stats"), Stats);
	if (!Exported.IsEmpty()) Result->SetStringField(TEXT("exported"), Exported);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetBoolField(TEXT("success"), !Problems.Any());
	return JsonToString(Result);
}

// ============================================================
// POST /api/env-query  { action: read|write|run|nodes, path, nodes (outline lines), querier, world, mode, max, dryRun, filter }
// CLAUDE-NOTE (2026-12-11): the query's own options are written, never its editor graph. The EQS editor's graph class is
// not exported, but when a query has no graph the editor builds one from the options on opening it, the same way it
// spawns nodes for options it has no node for. So a write drops the old graph (node positions are lost; disabled
// tests, which live only in the graph, too) after closing any editor that shows it.
// ============================================================
FString FBlueprintMCPServer::HandleEnvQuery(const FString& Body)
{
	using namespace BPMCPPack6;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Action = TEXT("read"), Path;
	bool bDryRun = false;
	Json->TryGetStringField(TEXT("action"), Action);
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();

	if (Action == TEXT("nodes"))
	{
		FString Filter;
		Json->TryGetStringField(TEXT("filter"), Filter);
		TSet<FTopLevelAssetPath> Derived;
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.GetDerivedClassNames({ UEnvQueryGenerator::StaticClass()->GetClassPathName(), UEnvQueryTest::StaticClass()->GetClassPathName() }, {}, Derived);
		for (const FTopLevelAssetPath& Class : Derived)
		{
			if (!Class.GetPackageName().ToString().StartsWith(TEXT("/Script/"))) LoadObject<UClass>(nullptr, *Class.ToString(), nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		FJsonValues Out;
		for (const UClass* Base : { UEnvQueryGenerator::StaticClass(), UEnvQueryTest::StaticClass() })
		{
			const bool bTest = Base == UEnvQueryTest::StaticClass();
			TArray<UClass*> Classes;
			GetDerivedClasses(Base, Classes);
			Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
			for (const UClass* Class : Classes)
			{
				if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_Hidden)) continue;
				if (Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_"))) continue;
				const FString Label = ClassLabel(Class, bTest ? TConstArrayView<const TCHAR*>(TestPrefixes) : TConstArrayView<const TCHAR*>(GeneratorPrefixes));
				if (!Filter.IsEmpty() && !Label.Contains(Filter) && Filter != (bTest ? TEXT("test") : TEXT("generator"))) continue;
				TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
				Item->SetStringField(TEXT("class"), Label);
				Item->SetStringField(TEXT("kind"), bTest ? TEXT("test") : TEXT("generator"));
				const FString Providers = ProviderNames(Class);
				Item->SetStringField(TEXT("properties"), ListProps(Class, EScope::Template) + (Providers.IsEmpty() ? FString() : TEXT("; values: ") + Providers));
				Out.Add(MakeShared<FJsonValueObject>(Item));
			}
		}
		Result->SetArrayField(TEXT("nodes"), Out);
		return JsonToString(Result);
	}

	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	UEnvQuery* Query = Load<UEnvQuery>(Path);

	if (Action == TEXT("write"))
	{
		const FJsonValues* Lines = nullptr;
		if (!Json->TryGetArrayField(TEXT("nodes"), Lines)) return MakeErrorJson(TEXT("Missing required field: nodes (the outline)"));
		if (GEditor && GEditor->PlayWorld) return MakeErrorJson(TEXT("Play-in-editor is running. Stop it first"));
		const bool bNew = !Query;
		if (bNew)
		{
			const FString Why = WhyNotNew(Path);
			if (!Why.IsEmpty()) return MakeErrorJson(Why);
		}
		FProblems Problems;
		// Tried on a throwaway query first; the real one is only touched when that went through.
		UEnvQuery* Tryout = NewObject<UEnvQuery>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UEnvQuery::StaticClass(), TEXT("BPMCP_EqsTryout")));
		{
			TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);
			Tryout->GetOptionsMutable() = Build(Tryout, *Lines, Problems);
		}
		bool bSaved = false;
		if (!Problems.Any() && !bDryRun)
		{
			if (bNew)
			{
				Query = NewObject<UEnvQuery>(CreatePackage(*Path), *FPackageName::GetShortName(Path), RF_Public | RF_Standalone | RF_Transactional);
				FAssetRegistryModule::AssetCreated(Query);
			}
			else if (GEditor) GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->CloseAllEditorsForAsset(Query);
			Query->Modify();
			Query->GetOptionsMutable() = Build(Query, *Lines, Problems);
			Query->EdGraph = nullptr;
			Query->MarkPackageDirty();
			bSaved = SaveGenericPackage(Query);
		}
		Result->SetArrayField(TEXT("nodes"), ReadQuery(!Problems.Any() && !bDryRun ? Query : Tryout));
		Tryout->MarkAsGarbage();
		UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: env query '%s' write: %d problems"), *Path, Problems.Items.Num());
		Result->SetStringField(TEXT("path"), Path);
		Result->SetArrayField(TEXT("problems"), Problems.Items);
		Result->SetBoolField(TEXT("dryRun"), bDryRun);
		Result->SetBoolField(TEXT("saved"), bSaved);
		Result->SetBoolField(TEXT("success"), !Problems.Any() && (bDryRun || bSaved));
		return JsonToString(Result);
	}

	if (!Query) return MakeErrorJson(FString::Printf(TEXT("'%s' is not an Environment Query"), *Path));
	if (Action == TEXT("read"))
	{
		Result->SetStringField(TEXT("path"), Path);
		Result->SetArrayField(TEXT("nodes"), ReadQuery(Query));
		return JsonToString(Result);
	}
	if (Action != TEXT("run")) return MakeErrorJson(TEXT("action must be read, write, run or nodes"));

	FString QuerierName, WorldName = TEXT("auto"), Mode = TEXT("all");
	int32 Max = 10;
	Json->TryGetStringField(TEXT("querier"), QuerierName);
	Json->TryGetStringField(TEXT("world"), WorldName);
	Json->TryGetStringField(TEXT("mode"), Mode);
	Json->TryGetNumberField(TEXT("max"), Max);
	if (QuerierName.IsEmpty()) return MakeErrorJson(TEXT("run needs a querier: the actor the query is asked for"));
	UWorld* World = nullptr;
	if (GEditor)
	{
		if (WorldName != TEXT("editor")) World = GEditor->PlayWorld;
		if (!World && WorldName == TEXT("game")) return MakeErrorJson(TEXT("The game is not running. Start it with start_pie, or use world=\"editor\""));
		if (!World) World = GEditor->GetEditorWorldContext().World();
	}
	if (!World) return MakeErrorJson(TEXT("No world to run in"));
	AActor* Querier = FindActor(World, QuerierName);
	if (!Querier) return MakeErrorJson(FString::Printf(TEXT("No actor '%s' in the %s"), *QuerierName, World->IsGameWorld() ? TEXT("game (PIE)") : TEXT("editor level")));
	UEnvQueryManager* Manager = UEnvQueryManager::GetCurrent(World);
	if (!Manager) return MakeErrorJson(TEXT("This world has no EQS manager (no AI system). Start the game with start_pie and use world=\"game\""));

	ForgetPrepared(Manager, Query);
	const double Start = FPlatformTime::Seconds();
	const TSharedPtr<FEnvQueryResult> Run = Manager->RunInstantQuery(FEnvQueryRequest(Query, Querier), Mode == TEXT("best") ? EEnvQueryRunMode::SingleResult : EEnvQueryRunMode::AllMatching);
	const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
	FJsonValues Items;
	if (Run.IsValid() && Run->IsSuccessful())
	{
		for (int32 i = 0; i < Run->Items.Num() && i < Max; ++i)
		{
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			const FVector L = Run->GetItemAsLocation(i);
			Item->SetArrayField(TEXT("location"), { MakeShared<FJsonValueNumber>(FMath::RoundToDouble(L.X)), MakeShared<FJsonValueNumber>(FMath::RoundToDouble(L.Y)), MakeShared<FJsonValueNumber>(FMath::RoundToDouble(L.Z)) });
			Item->SetNumberField(TEXT("score"), FMath::RoundToDouble(Run->GetItemScore(i) * 1000.0) / 1000.0);
			if (const AActor* Actor = Run->GetItemAsActor(i)) Item->SetStringField(TEXT("actor"), Actor->GetActorLabel());
			Items.Add(MakeShared<FJsonValueObject>(Item));
		}
	}
	Result->SetStringField(TEXT("path"), Path);
	Result->SetStringField(TEXT("world"), World->IsGameWorld() ? TEXT("game (PIE)") : TEXT("editor level"));
	Result->SetStringField(TEXT("querier"), Querier->GetActorLabel());
	Result->SetStringField(TEXT("status"), !Run.IsValid() ? TEXT("not run") : Run->IsSuccessful() ? TEXT("success") : StaticEnum<EEnvQueryStatus::Type>()->GetNameStringByValue(Run->GetRawStatus()));
	Result->SetNumberField(TEXT("found"), Run.IsValid() && Run->IsSuccessful() ? Run->Items.Num() : 0);
	Result->SetArrayField(TEXT("items"), Items);
	Result->SetNumberField(TEXT("ms"), FMath::RoundToDouble(Ms * 100.0) / 100.0);
	return JsonToString(Result);
}
