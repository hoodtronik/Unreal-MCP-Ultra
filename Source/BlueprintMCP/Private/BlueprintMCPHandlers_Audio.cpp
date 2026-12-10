#include "BlueprintMCPServer.h"
#include "BlueprintMCPAudioLibrary.h"
#include "AudioDevice.h"
#include "AudioParameter.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundDocumentBuilderRegistry.h"
#include "MetasoundDocumentInterface.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendSearchEngine.h"
#include "MetasoundSettings.h"
#include "MetasoundSource.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Sound/SoundGenerator.h"
#include "Sound/SoundSubmix.h"
#include "Sound/SoundWave.h"
#include "Subsystems/AssetEditorSubsystem.h"

// ============================================================
// Audio: what the scripting API cannot do. Everything else is in Tools/python/ue_audio.py.
//
// CLAUDE-NOTE (2026-12-10): Unreal's MetaSound builder is fully scriptable for WRITING, but script can neither list the
// available node classes nor the nodes of an existing asset, so both are read here. Rendering asks the sound for its
// generator and pulls samples from it directly: no audio device, no real time, so a MetaSound can be measured the
// moment it is built.
// ============================================================

namespace BPMCPAudio
{
	using FJsonValues = TArray<TSharedPtr<FJsonValue>>;

	TSharedPtr<FJsonValue> LiteralJson(const FMetasoundFrontendLiteral& Literal)
	{
		bool Bool = false;
		int32 Int = 0;
		float Float = 0;
		FString String;
		UObject* Object = nullptr;
		switch (Literal.GetType())
		{
		case EMetasoundFrontendLiteralType::Boolean: Literal.TryGet(Bool); return MakeShared<FJsonValueBoolean>(Bool);
		case EMetasoundFrontendLiteralType::Integer: Literal.TryGet(Int); return MakeShared<FJsonValueNumber>(Int);
		case EMetasoundFrontendLiteralType::Float: Literal.TryGet(Float); return MakeShared<FJsonValueNumber>(Float);
		case EMetasoundFrontendLiteralType::String: Literal.TryGet(String); return MakeShared<FJsonValueString>(String);
		case EMetasoundFrontendLiteralType::UObject: Literal.TryGet(Object); return MakeShared<FJsonValueString>(Object ? Object->GetPathName() : FString());
		default: break;
		}
		FJsonValues Items;
		TArray<bool> Bools;
		TArray<int32> Ints;
		TArray<float> Floats;
		TArray<FString> Strings;
		TArray<UObject*> Objects;
		if (Literal.TryGet(Bools)) for (const bool V : Bools) Items.Add(MakeShared<FJsonValueBoolean>(V));
		else if (Literal.TryGet(Ints)) for (const int32 V : Ints) Items.Add(MakeShared<FJsonValueNumber>(V));
		else if (Literal.TryGet(Floats)) for (const float V : Floats) Items.Add(MakeShared<FJsonValueNumber>(V));
		else if (Literal.TryGet(Strings)) for (const FString& V : Strings) Items.Add(MakeShared<FJsonValueString>(V));
		else if (Literal.TryGet(Objects)) for (const UObject* V : Objects) Items.Add(MakeShared<FJsonValueString>(V ? V->GetPathName() : FString()));
		else return MakeShared<FJsonValueNull>();
		return MakeShared<FJsonValueArray>(Items);
	}

	TArray<FMetasoundFrontendClass> AllClasses()
	{
		using namespace Metasound::Frontend;
#if UE_VERSION_OLDER_THAN(5, 8, 0)
		return ISearchEngine::Get().FindAllClasses(/*bInIncludeAllVersions=*/false);
#else
		TArray<FMetasoundFrontendClass> Out;
		for (const FMetaSoundClassInfo& Info : ISearchEngine::Get().FindAllClasses(ISearchEngine::EResultVersion::Highest))
		{
			FMetasoundFrontendClass Class;
			if (INodeClassRegistry::Get()->FindFrontendClassFromRegistered(FNodeClassRegistryKey(EMetasoundFrontendClassType::External, Info.ClassName, Info.Version), Class)) Out.Add(MoveTemp(Class));
		}
		return Out;
#endif
	}

	void AddLE(TArray<uint8>& Out, uint32 Value, int32 Bytes)
	{
		for (int32 i = 0; i < Bytes; ++i) Out.Add((uint8)(Value >> (8 * i)));
	}

	bool WriteWav(const FString& Path, const TArray<float>& Samples, int32 Channels, int32 Rate)
	{
		TArray<uint8> Out;
		const uint32 DataBytes = Samples.Num() * 3;
		Out.Reserve(44 + DataBytes);
		auto Tag = [&](const char* T) { Out.Append(reinterpret_cast<const uint8*>(T), 4); };
		Tag("RIFF"); AddLE(Out, 36 + DataBytes, 4); Tag("WAVE");
		Tag("fmt "); AddLE(Out, 16, 4); AddLE(Out, 1, 2); AddLE(Out, Channels, 2); AddLE(Out, Rate, 4); AddLE(Out, Rate * Channels * 3, 4); AddLE(Out, Channels * 3, 2); AddLE(Out, 24, 2);
		Tag("data"); AddLE(Out, DataBytes, 4);
		for (const float S : Samples) AddLE(Out, (uint32)FMath::RoundToInt32(FMath::Clamp(S, -1.f, 1.f) * 8388607.f), 3);
		return FFileHelper::SaveArrayToFile(Out, *Path);
	}
}

FString FBlueprintMCPServer::HandleMetaSoundNodes(const TMap<FString, FString>& Params)
{
	using namespace BPMCPAudio;
	TArray<FString> Words;
	UrlDecode(Params.FindRef(TEXT("query"))).ParseIntoArrayWS(Words);
	const bool bPins = Params.FindRef(TEXT("pins")) == TEXT("true");
	FJsonValues Out;
	for (const FMetasoundFrontendClass& Class : AllClasses())
	{
		const FMetasoundFrontendClassMetadata& Meta = Class.Metadata;
		if (Meta.GetType() != EMetasoundFrontendClassType::External) continue;
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		if (Meta.GetIsDeprecated()) continue;
#else
		if (EnumHasAnyFlags(Meta.GetAccessFlags(), EMetasoundFrontendClassAccessFlags::Deprecated)) continue;
#endif
		const FString Name = Meta.GetClassName().ToString();
		FString Category;
		for (const FText& Part : Meta.GetCategoryHierarchy()) Category += (Category.IsEmpty() ? TEXT("") : TEXT("/")) + Part.ToString();
		FString Haystack = Name + TEXT(" ") + Meta.GetDisplayName().ToString() + TEXT(" ") + Category;
		for (const FText& Word : Meta.GetKeywords()) Haystack += TEXT(" ") + Word.ToString();
		if (Words.ContainsByPredicate([&](const FString& Word) { return !Haystack.Contains(Word); })) continue;

		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("class"), Name);
		Item->SetStringField(TEXT("title"), Meta.GetDisplayName().ToString());
		Item->SetStringField(TEXT("category"), Category);
		Item->SetNumberField(TEXT("major"), Meta.GetVersion().Major);
		if (bPins)
		{
			Item->SetStringField(TEXT("description"), Meta.GetDescription().ToString());
			const FMetasoundFrontendClassInterface& Interface = Class.GetDefaultInterface();
			FJsonValues Inputs, Outputs;
			for (const FMetasoundFrontendClassInput& Pin : Interface.Inputs)
			{
				TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Pin.Name.ToString());
				P->SetStringField(TEXT("type"), Pin.TypeName.ToString());
				if (const FMetasoundFrontendLiteral* Default = Pin.FindConstDefault(Metasound::Frontend::DefaultPageID)) P->SetField(TEXT("default"), LiteralJson(*Default));
				Inputs.Add(MakeShared<FJsonValueObject>(P));
			}
			for (const FMetasoundFrontendClassOutput& Pin : Interface.Outputs)
			{
				TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Pin.Name.ToString());
				P->SetStringField(TEXT("type"), Pin.TypeName.ToString());
				Outputs.Add(MakeShared<FJsonValueObject>(P));
			}
			Item->SetArrayField(TEXT("inputs"), Inputs);
			Item->SetArrayField(TEXT("outputs"), Outputs);
		}
		Out.Add(MakeShared<FJsonValueObject>(Item));
	}
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetArrayField(TEXT("nodes"), Out);
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleGetMetaSoundSpec(const TMap<FString, FString>& Params)
{
	using namespace BPMCPAudio;
	const FString Path = UrlDecode(Params.FindRef(TEXT("asset")));
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: asset"));
	UObject* Asset = LoadObject<UObject>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	const IMetaSoundDocumentInterface* Interface = Cast<IMetaSoundDocumentInterface>(Asset);
	if (!Interface) return MakeErrorJson(Asset ? FString::Printf(TEXT("%s is a %s, not a MetaSound"), *Path, *Asset->GetClass()->GetName()) : FString::Printf(TEXT("%s was not found"), *Path));

	const FMetasoundFrontendDocument& Document = Interface->GetConstDocument();
	const FMetasoundFrontendGraph& Graph = Document.RootGraph.GetConstDefaultGraph();
	TMap<FGuid, const FMetasoundFrontendClass*> Classes;
	for (const FMetasoundFrontendClass& Class : Document.Dependencies) Classes.Add(Class.ID, &Class);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("asset"), Asset->GetPathName());
	Result->SetStringField(TEXT("class"), Asset->GetClass()->GetName());
	Result->SetBoolField(TEXT("preset"), Document.RootGraph.PresetOptions.bIsPreset);
	int32 Pages = 0;
	Document.RootGraph.IterateGraphPages([&Pages](const FMetasoundFrontendGraph&) { ++Pages; });
	Result->SetNumberField(TEXT("pages"), Pages);
	FJsonValues Interfaces;
	for (const FMetasoundFrontendVersion& Version : Document.Interfaces) Interfaces.Add(MakeShared<FJsonValueString>(Version.Name.ToString()));
	Result->SetArrayField(TEXT("interfaces"), Interfaces);

	const FMetasoundFrontendClassInterface& Root = Document.RootGraph.GetDefaultInterface();
	FJsonValues Inputs, Outputs;
	for (const FMetasoundFrontendClassInput& Input : Root.Inputs)
	{
		TSharedRef<FJsonObject> I = MakeShared<FJsonObject>();
		I->SetStringField(TEXT("name"), Input.Name.ToString());
		I->SetStringField(TEXT("type"), Input.TypeName.ToString());
		I->SetStringField(TEXT("node"), Input.NodeID.ToString());
		if (const FMetasoundFrontendLiteral* Default = Input.FindConstDefault(Metasound::Frontend::DefaultPageID)) I->SetField(TEXT("default"), LiteralJson(*Default));
		Inputs.Add(MakeShared<FJsonValueObject>(I));
	}
	for (const FMetasoundFrontendClassOutput& Output : Root.Outputs)
	{
		TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("name"), Output.Name.ToString());
		O->SetStringField(TEXT("type"), Output.TypeName.ToString());
		O->SetStringField(TEXT("node"), Output.NodeID.ToString());
		Outputs.Add(MakeShared<FJsonValueObject>(O));
	}
	Result->SetArrayField(TEXT("inputs"), Inputs);
	Result->SetArrayField(TEXT("outputs"), Outputs);

	TMap<FGuid, TMap<FGuid, FString>> PinNames; // node -> vertex -> name
	FJsonValues Nodes, Wires;
	for (const FMetasoundFrontendNode& Node : Graph.Nodes)
	{
		const FMetasoundFrontendClass* Class = Classes.FindRef(Node.ClassID);
		TMap<FGuid, FString>& Names = PinNames.Add(Node.GetID());
		for (const FMetasoundFrontendVertex& Pin : Node.Interface.Inputs) Names.Add(Pin.VertexID, Pin.Name.ToString());
		for (const FMetasoundFrontendVertex& Pin : Node.Interface.Outputs) Names.Add(Pin.VertexID, Pin.Name.ToString());
		TSharedRef<FJsonObject> N = MakeShared<FJsonObject>();
		N->SetStringField(TEXT("node"), Node.GetID().ToString());
		N->SetStringField(TEXT("name"), Node.Name.ToString());
		N->SetStringField(TEXT("class"), Class ? Class->Metadata.GetClassName().ToString() : FString(TEXT("(missing)")));
		N->SetNumberField(TEXT("major"), Class ? Class->Metadata.GetVersion().Major : 1);
		const EMetasoundFrontendClassType Type = Class ? Class->Metadata.GetType() : EMetasoundFrontendClassType::Invalid;
		N->SetStringField(TEXT("kind"), Type == EMetasoundFrontendClassType::Input ? TEXT("input") : Type == EMetasoundFrontendClassType::Output ? TEXT("output")
			: Type == EMetasoundFrontendClassType::External ? TEXT("node") : TEXT("other"));
		TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
		for (const FMetasoundFrontendVertexLiteral& Literal : Node.InputLiterals)
		{
			if (const FString* Pin = Names.Find(Literal.VertexID)) Values->SetField(*Pin, LiteralJson(Literal.Value));
		}
		N->SetObjectField(TEXT("values"), Values);
		Nodes.Add(MakeShared<FJsonValueObject>(N));
	}
	for (const FMetasoundFrontendEdge& Edge : Graph.Edges)
	{
		TSharedRef<FJsonObject> W = MakeShared<FJsonObject>();
		W->SetStringField(TEXT("from"), Edge.FromNodeID.ToString());
		W->SetStringField(TEXT("fromPin"), PinNames.FindRef(Edge.FromNodeID).FindRef(Edge.FromVertexID));
		W->SetStringField(TEXT("to"), Edge.ToNodeID.ToString());
		W->SetStringField(TEXT("toPin"), PinNames.FindRef(Edge.ToNodeID).FindRef(Edge.ToVertexID));
		Wires.Add(MakeShared<FJsonValueObject>(W));
	}
	Result->SetArrayField(TEXT("nodes"), Nodes);
	Result->SetArrayField(TEXT("wires"), Wires);
	Result->SetNumberField(TEXT("variables"), Graph.Variables.Num());
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleRenderSound(const FString& Body)
{
	using namespace BPMCPAudio;
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, File;
	double Seconds = 5.0;
	Json->TryGetStringField(TEXT("sound"), Path);
	Json->TryGetStringField(TEXT("file"), File);
	Json->TryGetNumberField(TEXT("seconds"), Seconds);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: sound"));
	if (Seconds <= 0 || Seconds > 600) return MakeErrorJson(TEXT("seconds must be between 0 and 600"));
	USoundWave* Sound = LoadObject<USoundWave>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Sound) return MakeErrorJson(FString::Printf(TEXT("%s was not found, or is not a MetaSound Source or other generated sound"), *Path));
	if (File.IsEmpty()) File = FPaths::ProjectSavedDir() / TEXT("BlueprintMCP/Audio") / Sound->GetName() + TEXT(".wav");
	File = FPaths::ConvertRelativePathToFull(File);

	Sound->InitResources();
	TArray<FAudioParameter> Parameters;
	const TSharedPtr<FJsonObject>* Given = nullptr;
	if (Json->TryGetObjectField(TEXT("parameters"), Given))
	{
		for (const auto& Pair : (*Given)->Values)
		{
			const FName Name(*FString(*Pair.Key));
			if (Pair.Value->Type == EJson::Boolean) Parameters.Emplace(Name, Pair.Value->AsBool());
			else if (Pair.Value->Type == EJson::Number) Parameters.Emplace(Name, (float)Pair.Value->AsNumber());
			else Parameters.Emplace(Name, Pair.Value->AsString());
		}
		Sound->InitParameters(Parameters);
	}

	FSoundGeneratorInitParams Init;
	Init.AudioDeviceID = GEngine && GEngine->GetMainAudioDevice() ? GEngine->GetMainAudioDevice()->DeviceID : 0;
	Init.SampleRate = 48000.f;
	Init.AudioMixerNumOutputFrames = 1024;
	Init.NumFramesPerCallback = 1024;
	Init.NumChannels = FMath::Max(1, Sound->NumChannels);
	Init.GraphName = Sound->GetName();
	// Far from the ids real playing sounds get, so this never shares a parameter channel with one.
	static uint64 NextInstance = 0x4D43500000000000ull;
	Init.InstanceID = ++NextInstance;
	ISoundGeneratorPtr Generator = Sound->CreateSoundGenerator(Init, MoveTemp(Parameters));
	if (!Generator.IsValid()) return MakeErrorJson(FString::Printf(TEXT("%s (%s) does not generate its own audio. Only MetaSound Sources and similar can be rendered"), *Path, *Sound->GetClass()->GetName()));

	// CLAUDE-NOTE: a MetaSound builds its graph on a background task and plays silence until that is done. There is no
	// public way to ask whether it is, and the builds are milliseconds, so wait once here: otherwise the result would
	// start with a random stretch of silence.
	FPlatformProcess::Sleep(0.4f);

	const int32 Channels = FMath::Max(1, Sound->NumChannels);
	const int32 Rate = 48000;
	const int32 Block = FMath::Max(Channels, Generator->GetDesiredNumSamplesToRenderPerCallback());
	const int32 Wanted = FMath::RoundToInt32(Seconds * Rate) * Channels;
	TArray<float> Samples;
	Samples.Reserve(Wanted + Block);
	Generator->OnBeginGenerate();
	bool bFinished = false;
	while (Samples.Num() < Wanted && !bFinished)
	{
		const int32 At = Samples.AddZeroed(Block);
		Generator->GetNextBuffer(Samples.GetData() + At, Block);
		bFinished = Generator->IsFinished();
	}
	Generator->OnEndGenerate();
	Generator.Reset();
	if (Samples.Num() > Wanted) Samples.SetNum(Wanted);

	float Peak = 0;
	int32 Bad = 0;
	for (float& S : Samples)
	{
		if (!FMath::IsFinite(S))
		{
			S = 0;
			++Bad;
		}
		Peak = FMath::Max(Peak, FMath::Abs(S));
	}
	if (!WriteWav(File, Samples, Channels, Rate)) return MakeErrorJson(FString::Printf(TEXT("Could not write %s"), *File));
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("file"), File);
	Result->SetNumberField(TEXT("seconds"), (double)Samples.Num() / Channels / Rate);
	Result->SetNumberField(TEXT("channels"), Channels);
	Result->SetBoolField(TEXT("finished"), bFinished);
	Result->SetNumberField(TEXT("peak"), Peak); // before clipping to the file's range
	Result->SetNumberField(TEXT("invalidSamples"), Bad);
	return JsonToString(Result);
}

FString UBlueprintMCPAudioLibrary::OverwriteMetaSound(UMetaSoundSourceBuilder* Builder, UMetaSoundSource* Asset)
{
	if (!Builder || !Asset) return TEXT("no builder or no MetaSound");
	// An open editor keeps its own builder on the old graph.
	if (UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr) Editors->CloseAllEditorsForAsset(Asset);
	const FMetasoundFrontendClassName ClassName = Asset->GetConstDocument().RootGraph.Metadata.GetClassName();
	Asset->Modify();
	Builder->InitNodeLocations();
	// CLAUDE-NOTE: UMetaSoundBuilderBase::Build(ExistingMetaSound) is meant for this, but it passes the old class name as a
	// pointer into the document that it then overwrites, so the asset ends up with a new name and every MetaSound that
	// uses it loses it. These are its steps with a copy of the name.
	Asset->UnregisterGraphWithFrontend();
	Metasound::Engine::FDocumentBuilderRegistry& Registry = Metasound::Engine::FDocumentBuilderRegistry::GetChecked();
	Registry.FinishBuilding(ClassName);
	{
		FMetaSoundFrontendDocumentBuilder Document{TScriptInterface<IMetaSoundDocumentInterface>(Asset)};
		Document.InitDocument(&Builder->GetConstBuilder().GetConstDocumentChecked(), &ClassName, /*bResetVersion=*/false);
	}
	Asset->ConformObjectToDocument();
	EMetaSoundBuilderResult Injected;
	Registry.FindOrBeginBuilding<UMetaSoundBuilderBase>(*Asset).InjectInputTemplateNodes(/*bForceNodeCreation=*/true, Injected);
	Asset->RebuildReferencedAssetClasses();
#if UE_VERSION_OLDER_THAN(5, 8, 0)
	Asset->UpdateAndRegisterForExecution();
#else
	Metasound::Frontend::FMetaSoundAssetRegistrationOptions Options;
	Options.PageOrder = UMetaSoundSettings::GetPageOrder();
	Asset->UpdateAndRegisterForExecution(Options);
#endif
	Asset->MarkPackageDirty();
	if (!(Asset->GetConstDocument().RootGraph.Metadata.GetClassName() == ClassName)) return TEXT("the MetaSound lost its class name, so MetaSounds that use it would break. Do not save it; reload it from disk");
	return FString();
}

void UBlueprintMCPAudioLibrary::SetSubmixParent(USoundSubmixWithParentBase* Submix, USoundSubmixBase* Parent)
{
	if (!Submix || !Parent) return;
	Parent->Modify();
	Submix->SetParentSubmix(Parent);
}
