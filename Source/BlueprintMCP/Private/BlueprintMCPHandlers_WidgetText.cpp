#include "BlueprintMCPServer.h"
#include "Animation/MovieScene2DTransformTrack.h"
#include "Animation/MovieSceneMarginTrack.h"
#include "Animation/WidgetAnimation.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Channels/MovieSceneChannelProxy.h"
#include "Channels/MovieSceneFloatChannel.h"
#include "Components/NamedSlotInterface.h"
#include "Components/PanelSlot.h"
#include "Components/PanelWidget.h"
#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "MovieScene.h"
#include "Slate/WidgetTransform.h"
#include "Styling/SlateColor.h"
#include "Tracks/MovieSceneColorTrack.h"
#include "Tracks/MovieSceneFloatTrack.h"
#include "UObject/PropertyIterator.h"
#include "UObject/UObjectIterator.h"
#include "WidgetBlueprint.h"
#if __has_include("Misc/StringOutputDevice.h") // in UnrealString.h on 5.6
#include "Misc/StringOutputDevice.h"
#endif

// ============================================================
// Widget text + widget animations: a whole UMG layout read and written as one spec.
//
// CLAUDE-NOTE (2026-12-10): the same contract as graph text (BlueprintMCPHandlers_GraphText.cpp): one transaction,
// compile after it closes, and any problem or new compile error is undone with nothing saved. The text itself lives in
// Tools/src/widget-text.ts. Widget names are unique in a tree, so a name is the identity and no ids are needed.
// Existing widgets are edited in place, never recreated, so what the text cannot show (navigation rules, bindings,
// designer state) survives a read-edit-write.
// ============================================================

namespace BPMCPGraphText
{
	// Defined in BlueprintMCPHandlers_GraphText.cpp.
	void Compile(UBlueprint* BP, TArray<FString>& Errors, TArray<FString>& Warnings);
}

namespace BPMCPWidgetText
{
	using FJsonValues = TArray<TSharedPtr<FJsonValue>>;

	const FName IsVariableName(TEXT("bIsVariable"));

	FJsonValues Strings(const TArray<FString>& In)
	{
		FJsonValues Out;
		for (const FString& S : In) Out.Add(MakeShared<FJsonValueString>(S));
		return Out;
	}

	// ---------------- properties ----------------

	/** What the designer's Details panel would let a person change, plus "Is Variable". */
	bool IsTextProperty(const FProperty* Prop)
	{
		if (Prop->ArrayDim != 1) return false;
		if (Prop->GetFName() == IsVariableName) return true;
		return Prop->HasAnyPropertyFlags(CPF_Edit)
			&& !Prop->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst | CPF_DisableEditOnTemplate | CPF_InstancedReference | CPF_ContainsInstancedReference | CPF_Deprecated)
			&& !Prop->IsA<FDelegateProperty>() && !Prop->IsA<FMulticastDelegateProperty>();
	}

	/** The checkbox drawn in front of an optional value (Size Box "Width Override"), or null. */
	const FBoolProperty* ToggleOf(const FProperty* Prop)
	{
		const FString Condition = Prop->GetMetaData(TEXT("EditCondition"));
		const FBoolProperty* Toggle = Condition.IsEmpty() || !Prop->GetOwnerClass() ? nullptr : FindFProperty<FBoolProperty>(Prop->GetOwnerClass(), *Condition);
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

	FString ExportValue(const FProperty* Prop, const UObject* Object, const UObject* Defaults)
	{
		FString Out;
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Object);
		if (const FTextProperty* Text = CastField<FTextProperty>(Prop))
		{
			// Only the words: its localization key is kept for as long as the words stay the same (ImportProps).
			const FText Words = Text->GetPropertyValue(Value);
			if (!Words.IsFromStringTable()) return Words.ToString();
		}
		// Structs are written as their difference from the default. Containers are not: items would be compared with the
		// default's item at the same index, and reading that back would need those items to be there already.
		const void* Delta = Prop->IsA<FStructProperty>() ? Prop->ContainerPtrToValuePtr<void>(Defaults) : nullptr;
		Prop->ExportTextItem_Direct(Out, Value, Delta, const_cast<UObject*>(Object), PPF_None);
		return Prop->IsA<FNumericProperty>() || Out.StartsWith(TEXT("(")) ? TrimZeros(Out) : Out;
	}

	TSharedRef<FJsonObject> ExportProps(const UObject* Object)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		const UObject* Defaults = Object->GetClass()->GetDefaultObject();
		for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
		{
			const FProperty* Prop = *It;
			if (!IsTextProperty(Prop) || Prop->Identical_InContainer(Object, Defaults)) continue;
			Out->SetStringField(Prop->GetName(), ExportValue(Prop, Object, Defaults));
			// Writing an optional value ticks its checkbox, so one that is set but unticked has to say so.
			const FBoolProperty* Toggle = ToggleOf(Prop);
			if (Toggle && !Toggle->GetPropertyValue_InContainer(Object)) Out->SetStringField(Toggle->GetName(), TEXT("False"));
		}
		return Out;
	}

	FString ListProps(const UClass* Class)
	{
		TArray<FString> Names;
		for (TFieldIterator<FProperty> It(Class); It; ++It)
		{
			if (IsTextProperty(*It)) Names.Add(It->GetName());
		}
		Names.Sort();
		return FString::Join(Names, TEXT(", "));
	}

	FString ImportValue(const FProperty* Prop, UObject* Object, const FString& Value)
	{
		void* Address = Prop->ContainerPtrToValuePtr<void>(Object);
		const FTextProperty* Text = CastField<FTextProperty>(Prop);
		if (Text && !Value.StartsWith(TEXT("NSLOCTEXT(")) && !Value.StartsWith(TEXT("INVTEXT(")) && !Value.StartsWith(TEXT("LOCTABLE(")))
		{
			Text->SetPropertyValue(Address, FText::AsCultureInvariant(Value));
			return FString();
		}
		// CLAUDE-NOTE: Unreal skips an unknown struct member and only logs it, and only when LogExec is verbose. Without
		// this a misspelt member reports success and does nothing. So: make it speak, and count any word as a failure.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogExec, ELogVerbosity::Verbose);
		FStringOutputDevice Complaints;
		const TCHAR* End = Prop->ImportText_Direct(*Value, Address, Object, PPF_None, &Complaints);
		while (End && FChar::IsWhitespace(*End)) ++End;
		if (End && !*End && Complaints.IsEmpty()) return FString();
		return FString::Printf(TEXT("'%s' is not a valid %s%s%s"), *Value, *Prop->GetCPPType(),
			Complaints.IsEmpty() ? TEXT("") : TEXT(": "), *Complaints.TrimStartAndEnd());
	}

	/** Set values on a widget or slot. bReplace: what is not mentioned goes back to the class default. */
	FString ImportProps(UObject* Object, const TSharedPtr<FJsonObject>& Props, bool bReplace)
	{
		const UClass* Class = Object->GetClass();
		const UObject* Defaults = Class->GetDefaultObject();
		TMap<const FProperty*, FString> Values;
		TArray<FString> Bad;
		if (Props.IsValid())
		{
			for (const auto& Pair : Props->Values)
			{
				const FString Name(*Pair.Key);
				const FProperty* Prop = Class->FindPropertyByName(FName(*Name));
				if (Prop && IsTextProperty(Prop)) Values.Add(Prop, Pair.Value->AsString());
				else Bad.Add(FString::Printf(TEXT("%s has no property '%s'. It has: %s"), *Class->GetName(), *Name, *ListProps(Class)));
			}
		}
		if (Bad.Num()) return FString::Join(Bad, TEXT("; "));
		// CLAUDE-NOTE: a value that already reads the same is not touched at all. Its text is not all of it: a localization
		// key, and any digits after the sixth decimal, would be lost by writing it back.
		TSet<const FProperty*> Same;
		for (const auto& Pair : Values)
		{
			if (ExportValue(Pair.Key, Object, Defaults).Equals(Pair.Value, ESearchCase::CaseSensitive)) Same.Add(Pair.Key);
		}
		if (bReplace)
		{
			for (TFieldIterator<FProperty> It(Class); It; ++It)
			{
				if (IsTextProperty(*It) && !Same.Contains(*It)) It->CopyCompleteValue_InContainer(Object, Defaults);
			}
		}
		for (const auto& Pair : Values)
		{
			const FString Why = Same.Contains(Pair.Key) ? FString() : ImportValue(Pair.Key, Object, Pair.Value);
			if (!Why.IsEmpty()) Bad.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key->GetName(), *Why));
			const FBoolProperty* Toggle = ToggleOf(Pair.Key);
			if (Toggle && !Values.Contains(Toggle)) Toggle->SetPropertyValue_InContainer(Object, true);
		}
		return FString::Join(Bad, TEXT("; "));
	}

	// ---------------- tree ----------------

	struct FPlace
	{
		UPanelWidget* Panel = nullptr;
		UObject* Host = nullptr; // a user widget (or the tree itself) with named slots
		FName HostSlot;
	};

	FPlace PlaceOf(UWidgetTree* Tree, UWidget* Widget)
	{
		FPlace Place;
		Place.Panel = Widget->GetParent();
		if (Place.Panel || Tree->RootWidget == Widget) return Place;
		auto Try = [&Place, Widget](UObject* Object)
		{
			INamedSlotInterface* Host = Cast<INamedSlotInterface>(Object);
			const FName HostSlot = Host ? Host->FindSlotForContent(Widget) : NAME_None;
			if (!HostSlot.IsNone())
			{
				Place.Host = Object;
				Place.HostSlot = HostSlot;
			}
		};
		Try(Tree);
		Tree->ForEachWidget([&](UWidget* Other) { if (!Place.Host) Try(Other); });
		return Place;
	}

	void Detach(UWidgetTree* Tree, UWidget* Widget)
	{
		const FPlace Place = PlaceOf(Tree, Widget);
		if (Place.Panel) Place.Panel->RemoveChild(Widget);
		else if (Place.Host) Cast<INamedSlotInterface>(Place.Host)->SetContentForSlot(Place.HostSlot, nullptr);
		else if (Tree->RootWidget == Widget) Tree->RootWidget = nullptr;
	}

	/** Native classes by name, Widget Blueprints by asset path. */
	FString ClassLabel(const UClass* Class)
	{
		return Class->ClassGeneratedBy ? Class->GetOutermost()->GetName() : Class->GetName();
	}

	UClass* FindWidgetClass(const FString& Label, FString& Why)
	{
		UClass* Class = nullptr;
		if (Label.Contains(TEXT("/")))
		{
			const FString Package = FPackageName::ObjectPathToPackageName(Label);
			Class = LoadObject<UClass>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package) + TEXT("_C")), nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		else
		{
			Class = FindFirstObject<UClass>(*Label, EFindFirstObjectOptions::NativeFirst);
			if ((!Class || !Class->IsChildOf<UWidget>()) && Label.StartsWith(TEXT("U"))) Class = FindFirstObject<UClass>(*Label.Mid(1), EFindFirstObjectOptions::NativeFirst);
		}
		if (!Class || !Class->IsChildOf<UWidget>())
		{
			Why = FString::Printf(TEXT("'%s' is not a widget class. Use a native name (CanvasPanel, Overlay, VerticalBox, HorizontalBox, GridPanel, SizeBox, ScaleBox, Border, ")
				TEXT("ScrollBox, WidgetSwitcher, TextBlock, RichTextBlock, Image, Button, ProgressBar, Slider, CheckBox, EditableTextBox, ComboBoxString, Spacer, NamedSlot) ")
				TEXT("or the asset path of a Widget Blueprint (/Game/UI/WBP_Name)"), *Label);
			return nullptr;
		}
		if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
		{
			Why = FString::Printf(TEXT("'%s' cannot be placed (abstract or deprecated)"), *Label);
			return nullptr;
		}
		return Class;
	}

	/**
	 * Whether a widget class is, or anywhere inside it uses, this Widget Blueprint.
	 * CLAUDE-NOTE: UWidgetBlueprint::IsWidgetFreeFromCircularReferences looks only at placed widgets with
	 * WidgetGeneratedBy set and one level deep, and missed a direct A-in-B-in-A in the tests.
	 */
	bool Uses(const UClass* Class, const UWidgetBlueprint* BP, TSet<const UClass*>& Seen)
	{
		for (; Class; Class = Class->GetSuperClass())
		{
			const UWidgetBlueprint* Other = Cast<UWidgetBlueprint>(Class->ClassGeneratedBy);
			if (!Other || Seen.Contains(Class)) return false;
			Seen.Add(Class);
			if (Other == BP) return true;
			TArray<UWidget*> Inside;
			if (Other->WidgetTree) Other->WidgetTree->GetAllWidgets(Inside);
			for (const UWidget* Widget : Inside) if (Uses(Widget->GetClass(), BP, Seen)) return true;
		}
		return false;
	}

	/**
	 * Free a name held only by an object that is no longer part of the Blueprint.
	 * CLAUDE-NOTE: undoing a creation takes the object out of the tree but leaves it alive under its old name until the
	 * next garbage collection, so a dry run followed by the real write would otherwise find its own name taken.
	 */
	void ReleaseName(UObject* Outer, const FString& Name, bool bInUse)
	{
		UObject* Left = bInUse ? nullptr : StaticFindObjectFast(nullptr, Outer, FName(*Name));
		if (Left && (Left->IsA<UWidget>() || Left->IsA<UWidgetAnimation>())) Left->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors);
	}

	void ExportWidget(UWidgetBlueprint* BP, UWidget* Widget, int32 Depth, FName InSlot, FJsonValues& Out)
	{
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("name"), Widget->GetName());
		Item->SetStringField(TEXT("class"), ClassLabel(Widget->GetClass()));
		Item->SetNumberField(TEXT("depth"), Depth);
		if (!InSlot.IsNone()) Item->SetStringField(TEXT("in"), InSlot.ToString());
		Item->SetObjectField(TEXT("props"), ExportProps(Widget));
		if (Widget->Slot) Item->SetObjectField(TEXT("slot"), ExportProps(Widget->Slot));
		TArray<FString> Notes;
		for (const FDelegateEditorBinding& Binding : BP->Bindings)
		{
			if (Binding.ObjectName == Widget->GetName())
			{
				Notes.Add(FString::Printf(TEXT("%s is bound to %s"), *Binding.PropertyName.ToString(),
					*(Binding.FunctionName.IsNone() ? Binding.SourceProperty : Binding.FunctionName).ToString()));
			}
		}
		if (Widget->Navigation) Notes.Add(TEXT("has navigation rules"));
		if (Notes.Num()) Item->SetArrayField(TEXT("notes"), Strings(Notes));
		Out.Add(MakeShared<FJsonValueObject>(Item));

		if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (UWidget* Child : Panel->GetAllChildren()) if (Child) ExportWidget(BP, Child, Depth + 1, NAME_None, Out);
		}
		if (INamedSlotInterface* Host = Cast<INamedSlotInterface>(Widget))
		{
			TArray<FName> Names;
			Host->GetSlotNames(Names);
			for (const FName& Name : Names)
			{
				if (UWidget* Content = Host->GetContentForSlot(Name)) ExportWidget(BP, Content, Depth + 1, Name, Out);
			}
		}
	}

	FJsonValues ExportTree(UWidgetBlueprint* BP)
	{
		FJsonValues Out;
		if (BP->WidgetTree->RootWidget) ExportWidget(BP, BP->WidgetTree->RootWidget, 0, NAME_None, Out);
		for (const auto& Pair : BP->WidgetTree->NamedSlotBindings)
		{
			if (Pair.Value) ExportWidget(BP, Pair.Value, 0, Pair.Key, Out);
		}
		return Out;
	}

	/** Slots this Widget Blueprint can fill because its parent is itself a Widget Blueprint with Named Slots. */
	TArray<FString> InheritedSlots(UWidgetBlueprint* BP)
	{
		TArray<FString> Out;
#if WITH_EDITORONLY_DATA
		if (const UWidgetBlueprintGeneratedClass* Class = Cast<UWidgetBlueprintGeneratedClass>(BP->ParentClass))
		{
			for (const FName& Name : Class->AvailableNamedSlots) Out.Add(Name.ToString());
		}
#endif
		return Out;
	}

	// ---------------- animations ----------------

	const TCHAR* TransformChannels[] = { TEXT("X"), TEXT("Y"), TEXT("Angle"), TEXT("ScaleX"), TEXT("ScaleY"), TEXT("ShearX"), TEXT("ShearY") };
	const TCHAR* ColorChannels[] = { TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A") };
	const TCHAR* MarginChannels[] = { TEXT("Left"), TEXT("Top"), TEXT("Right"), TEXT("Bottom") };
	const TCHAR* FloatChannels[] = { TEXT("Value") };

	struct FTrackKind
	{
		UClass* Class = nullptr;
		TArrayView<const TCHAR*> Channels;
		TArray<float> Current; // the value the widget has now, for channels without keys
	};

	/** Walk "LayoutData.Offsets" from an object to the value it names. */
	const FProperty* ResolvePath(const UObject* Object, const FString& Path, const void*& OutValue)
	{
		TArray<FString> Parts;
		Path.ParseIntoArray(Parts, TEXT("."));
		const UStruct* Scope = Object->GetClass();
		const void* Container = Object;
		const FProperty* Prop = nullptr;
		for (const FString& Part : Parts)
		{
			Prop = Scope ? Scope->FindPropertyByName(FName(*Part)) : nullptr;
			if (!Prop) return nullptr;
			Container = Prop->ContainerPtrToValuePtr<void>(Container);
			const FStructProperty* Struct = CastField<FStructProperty>(Prop);
			Scope = Struct ? Struct->Struct.Get() : nullptr;
		}
		OutValue = Container;
		return Prop;
	}

	bool KindOf(const FProperty* Prop, const void* Value, FTrackKind& Out)
	{
		if (Prop->IsA<FFloatProperty>())
		{
			Out.Class = UMovieSceneFloatTrack::StaticClass();
			Out.Channels = FloatChannels;
			Out.Current = { *static_cast<const float*>(Value) };
			return true;
		}
		const FStructProperty* Struct = CastField<FStructProperty>(Prop);
		if (!Struct) return false;
		if (Struct->Struct == FWidgetTransform::StaticStruct())
		{
			const FWidgetTransform& T = *static_cast<const FWidgetTransform*>(Value);
			Out.Class = UMovieScene2DTransformTrack::StaticClass();
			Out.Channels = TransformChannels;
			Out.Current = { (float)T.Translation.X, (float)T.Translation.Y, T.Angle, (float)T.Scale.X, (float)T.Scale.Y, (float)T.Shear.X, (float)T.Shear.Y };
			return true;
		}
		const bool bSlateColor = Struct->Struct == FSlateColor::StaticStruct();
		if (bSlateColor || Struct->Struct == TBaseStructure<FLinearColor>::Get())
		{
			const FLinearColor C = bSlateColor ? static_cast<const FSlateColor*>(Value)->GetSpecifiedColor() : *static_cast<const FLinearColor*>(Value);
			Out.Class = UMovieSceneColorTrack::StaticClass();
			Out.Channels = ColorChannels;
			Out.Current = { C.R, C.G, C.B, C.A };
			return true;
		}
		if (Struct->Struct == FMargin::StaticStruct())
		{
			const FMargin& M = *static_cast<const FMargin*>(Value);
			Out.Class = UMovieSceneMarginTrack::StaticClass();
			Out.Channels = MarginChannels;
			Out.Current = { M.Left, M.Top, M.Right, M.Bottom };
			return true;
		}
		return false;
	}

	TArrayView<const TCHAR*> ChannelsOf(const UMovieSceneTrack* Track)
	{
		if (Track->IsA<UMovieSceneFloatTrack>()) return FloatChannels;
		if (Track->IsA<UMovieScene2DTransformTrack>()) return TransformChannels;
		if (Track->IsA<UMovieSceneColorTrack>()) return ColorChannels;
		if (Track->IsA<UMovieSceneMarginTrack>()) return MarginChannels;
		return {};
	}

	/**
	 * A section's curves in the order of the names above.
	 * CLAUDE-NOTE: looked up by property name, because the order in a section's channel proxy is not the order people
	 * write (a margin section lists Top before Left).
	 */
	TArray<FMovieSceneFloatChannel*> CurvesOf(UMovieSceneSection* Section, const UMovieSceneTrack* Track)
	{
		TArray<FMovieSceneFloatChannel*> Out;
		auto Add = [&](const TCHAR* Name, int32 Count = 1)
		{
			const FStructProperty* Prop = FindFProperty<FStructProperty>(Section->GetClass(), Name);
			if (!Prop || Prop->ArrayDim != Count || Prop->Struct != FMovieSceneFloatChannel::StaticStruct()) return;
			for (int32 i = 0; i < Count; ++i) Out.Add(Prop->ContainerPtrToValuePtr<FMovieSceneFloatChannel>(Section, i));
		};
		if (Track->IsA<UMovieScene2DTransformTrack>())
		{
			Add(TEXT("Translation"), 2);
			Add(TEXT("Rotation"));
			Add(TEXT("Scale"), 2);
			Add(TEXT("Shear"), 2);
		}
		else if (Track->IsA<UMovieSceneColorTrack>()) for (const TCHAR* Name : { TEXT("RedCurve"), TEXT("GreenCurve"), TEXT("BlueCurve"), TEXT("AlphaCurve") }) Add(Name);
		else if (Track->IsA<UMovieSceneMarginTrack>()) for (const TCHAR* Name : { TEXT("LeftCurve"), TEXT("TopCurve"), TEXT("RightCurve"), TEXT("BottomCurve") }) Add(Name);
		else if (Track->IsA<UMovieSceneFloatTrack>()) Add(TEXT("FloatCurve"));
		return Out;
	}

	FJsonValues ExportAnimations(UWidgetBlueprint* BP)
	{
		FJsonValues Out;
		for (const UWidgetAnimation* Anim : BP->Animations)
		{
			if (!Anim || !Anim->MovieScene) continue;
			const UMovieScene* Scene = Anim->MovieScene;
			const FFrameRate Ticks = Scene->GetTickResolution();
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("name"), Anim->GetName());
			Item->SetNumberField(TEXT("start"), Anim->GetStartTime());
			Item->SetNumberField(TEXT("end"), Anim->GetEndTime());
			FJsonValues Tracks;
			for (const FMovieSceneBinding& Binding : Scene->GetBindings())
			{
				const FWidgetAnimationBinding* Bound = Anim->AnimationBindings.FindByPredicate([&](const FWidgetAnimationBinding& B) { return B.AnimationGuid == Binding.GetObjectGuid(); });
				for (const UMovieSceneTrack* Track : Binding.GetTracks())
				{
					TSharedRef<FJsonObject> T = MakeShared<FJsonObject>();
					const bool bSlot = Bound && !Bound->SlotWidgetName.IsNone();
					T->SetStringField(TEXT("widget"), !Bound ? FString(TEXT("(missing)")) : Bound->bIsRootWidget ? FString(TEXT("self")) : Bound->WidgetName.ToString());
					const UMovieScenePropertyTrack* PropertyTrack = Cast<UMovieScenePropertyTrack>(Track);
					T->SetStringField(TEXT("property"), (bSlot ? FString(TEXT("Slot.")) : FString()) + (PropertyTrack ? PropertyTrack->GetPropertyPath().ToString() : Track->GetClass()->GetName()));
					const TArrayView<const TCHAR*> Names = ChannelsOf(Track);
					TSharedRef<FJsonObject> Channels = MakeShared<FJsonObject>();
					for (UMovieSceneSection* Section : Track->GetAllSections())
					{
						const TArray<FMovieSceneFloatChannel*> Curves = CurvesOf(Section, Track);
						for (int32 c = 0; c < FMath::Min(Curves.Num(), Names.Num()); ++c)
						{
							FJsonValues Keys;
							const TArrayView<const FFrameNumber> Times = Curves[c]->GetTimes();
							const TArrayView<const FMovieSceneFloatValue> Values = Curves[c]->GetValues();
							for (int32 k = 0; k < Times.Num(); ++k)
							{
								TSharedRef<FJsonObject> Key = MakeShared<FJsonObject>();
								Key->SetNumberField(TEXT("time"), Ticks.AsSeconds(Times[k]));
								Key->SetNumberField(TEXT("value"), Values[k].Value);
								const ERichCurveInterpMode Mode = Values[k].InterpMode;
								Key->SetStringField(TEXT("ease"), Mode == RCIM_Linear ? TEXT("linear") : Mode == RCIM_Constant ? TEXT("hold") : TEXT("smooth"));
								Keys.Add(MakeShared<FJsonValueObject>(Key));
							}
							if (Keys.Num()) Channels->SetArrayField(Names[c], Keys);
						}
					}
					T->SetObjectField(TEXT("channels"), Channels);
					if (Names.Num() == 0) T->SetBoolField(TEXT("opaque"), true);
					Tracks.Add(MakeShared<FJsonValueObject>(T));
				}
			}
			Item->SetArrayField(TEXT("tracks"), Tracks);
			Out.Add(MakeShared<FJsonValueObject>(Item));
		}
		return Out;
	}

	// ---------------- the guarded edit ----------------

	/** Everything these tools can touch, to prove that an undo really restored it. */
	TSharedRef<FJsonObject> Fingerprint(UWidgetBlueprint* BP)
	{
		TSharedRef<FJsonObject> All = MakeShared<FJsonObject>();
		All->SetArrayField(TEXT("tree"), ExportTree(BP));
		All->SetArrayField(TEXT("animations"), ExportAnimations(BP));
		TArray<FString> Names;
		for (const auto& Pair : BP->WidgetVariableNameToGuidMap) Names.Add(Pair.Key.ToString() + Pair.Value.ToString());
		Names.Sort();
		All->SetArrayField(TEXT("variables"), Strings(Names));
		All->SetNumberField(TEXT("bindings"), BP->Bindings.Num());
		return All;
	}

	/**
	 * Put back values that an undo did not.
	 * CLAUDE-NOTE: CommonUI's text block leaves its font and colour out when it is serialized, because it takes them
	 * from its style again on load. Undo serializes too, but does not load, so it ends with a magenta font-less text.
	 */
	void Repair(UWidgetBlueprint* BP, const FJsonValues& Tree)
	{
		for (const TSharedPtr<FJsonValue>& V : Tree)
		{
			const TSharedPtr<FJsonObject> Spec = V->AsObject();
			if (UWidget* Widget = BP->WidgetTree->FindWidget(FName(*Spec->GetStringField(TEXT("name"))))) ImportProps(Widget, Spec->GetObjectField(TEXT("props")), /*bReplace=*/true);
		}
	}

	void Remember(UWidgetBlueprint* BP)
	{
		auto Modify = [](UObject* Object)
		{
			if (!Object) return;
			Object->SetFlags(RF_Transactional);
			Object->Modify();
		};
		Modify(BP);
		Modify(BP->WidgetTree);
		BP->WidgetTree->ForEachWidget([&](UWidget* Widget)
		{
			Modify(Widget);
			Modify(Widget->Slot);
		});
	}

	struct FProblems
	{
		FJsonValues Items;
		void Add(const TSharedPtr<FJsonObject>& Spec, const FString& Message)
		{
			TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
			double Line = 0;
			if (Spec.IsValid() && Spec->TryGetNumberField(TEXT("line"), Line)) P->SetNumberField(TEXT("line"), Line);
			P->SetStringField(TEXT("message"), Message);
			Items.Add(MakeShared<FJsonValueObject>(P));
		}
	};

	/** Why an edit cannot start now, or empty. */
	FString NotNow()
	{
		if (!GEditor) return TEXT("The editor is not available");
		if (GEditor->IsTransactionActive()) return TEXT("An undo transaction is open (begin_transaction?). Call end_transaction first");
		if (GEditor->PlayWorld) return TEXT("Play-in-editor is running. Stop it first");
		return FString();
	}

	// ---------------- writing the tree ----------------

	struct FItem
	{
		TSharedPtr<FJsonObject> Spec;
		UWidget* Widget = nullptr;
		FString Parent;
		FName InSlot;
		bool bNew = false;
	};

	void Remove(UWidgetBlueprint* BP, UWidget* Widget, TArray<FString>& Deleted)
	{
		TArray<UWidget*> All;
		UWidgetTree::GetChildWidgets(Widget, All);
		All.Insert(Widget, 0);
		Detach(BP->WidgetTree, Widget);
		for (UWidget* W : All)
		{
			const FString Name = W->GetName();
			Deleted.Add(Name);
			BP->Bindings.RemoveAll([&](const FDelegateEditorBinding& B) { return B.ObjectName == Name; });
			BP->OnVariableRemoved(W->GetFName());
			// Out of the way, so that the name is free again.
			W->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors);
		}
	}

	/** Put a widget where the text has it. Returns why not, or empty. */
	FString Attach(UWidgetBlueprint* BP, const FItem& Item, UWidget* Parent)
	{
		UWidgetTree* Tree = BP->WidgetTree;
		const FPlace Now = Item.bNew ? FPlace() : PlaceOf(Tree, Item.Widget);
		for (UWidget* Up = Parent; Up; Up = Up->GetParent())
		{
			if (Up == Item.Widget) return FString::Printf(TEXT("%s cannot be inside itself"), *Up->GetName());
		}
		if (!Item.InSlot.IsNone())
		{
			UObject* HostObject = Parent ? static_cast<UObject*>(Parent) : Tree;
			INamedSlotInterface* Host = Cast<INamedSlotInterface>(HostObject);
			TArray<FString> Names;
			if (!Parent) Names = InheritedSlots(BP);
			else if (Host)
			{
				TArray<FName> SlotNames;
				Host->GetSlotNames(SlotNames);
				for (const FName& Name : SlotNames) Names.Add(Name.ToString());
			}
			if (!Names.Contains(Item.InSlot.ToString()) && !(Now.Host == HostObject && Now.HostSlot == Item.InSlot))
			{
				return FString::Printf(TEXT("%s has no named slot '%s'. Named slots: %s"), Parent ? *Parent->GetName() : TEXT("the parent Widget Blueprint"),
					*Item.InSlot.ToString(), Names.Num() ? *FString::Join(Names, TEXT(", ")) : TEXT("(none)"));
			}
			if (Now.Host == HostObject && Now.HostSlot == Item.InSlot) return FString();
			if (UWidget* Other = Host->GetContentForSlot(Item.InSlot)) return FString::Printf(TEXT("the slot '%s' already holds %s"), *Item.InSlot.ToString(), *Other->GetName());
			if (!Item.bNew) Detach(Tree, Item.Widget);
			Host->SetContentForSlot(Item.InSlot, Item.Widget);
			return FString();
		}
		if (!Parent)
		{
			if (Tree->RootWidget == Item.Widget) return FString();
			if (Tree->RootWidget) return FString::Printf(TEXT("only one widget can be at the top and that is %s. Indent this line under a panel"), *Tree->RootWidget->GetName());
			if (!Item.bNew) Detach(Tree, Item.Widget);
			Tree->RootWidget = Item.Widget;
			return FString();
		}
		UPanelWidget* Panel = Cast<UPanelWidget>(Parent);
		if (!Panel)
		{
			return FString::Printf(TEXT("%s is a %s, which cannot hold other widgets%s"), *Parent->GetName(), *Parent->GetClass()->GetName(),
				Cast<INamedSlotInterface>(Parent) ? TEXT(" except in a named slot ('in SlotName')") : TEXT(""));
		}
		if (Now.Panel == Panel) return FString();
		if (!Panel->CanAddMoreChildren()) return FString::Printf(TEXT("%s (%s) holds only one widget and already has one"), *Parent->GetName(), *Parent->GetClass()->GetName());
		if (!Item.bNew) Detach(Tree, Item.Widget);
		return Panel->AddChild(Item.Widget) ? FString() : FString::Printf(TEXT("%s did not accept it"), *Parent->GetName());
	}

	/** Make the children of each panel follow the order of the text. bStrict: the text lists them all. */
	void Reorder(const TArray<FItem>& Items, bool bStrict)
	{
		TMap<UPanelWidget*, TArray<const FItem*>> ByPanel;
		for (const FItem& Item : Items)
		{
			if (Item.Widget->GetParent() && !Item.Parent.IsEmpty()) ByPanel.FindOrAdd(Item.Widget->GetParent()).Add(&Item);
		}
		for (auto& Pair : ByPanel)
		{
			TArray<UWidget*> Order = Pair.Key->GetAllChildren();
			const TArray<const FItem*>& Listed = Pair.Value;
			// New lines above an existing sibling go right before it.
			const int32 FirstOld = Listed.IndexOfByPredicate([](const FItem* I) { return !I->bNew; });
			for (int32 i = 0; i < FirstOld; ++i)
			{
				Order.Remove(Listed[i]->Widget);
				Order.Insert(Listed[i]->Widget, Order.Find(Listed[FirstOld]->Widget));
			}
			for (int32 i = 1; i < Listed.Num(); ++i)
			{
				const int32 Previous = Order.Find(Listed[i - 1]->Widget);
				const int32 Index = Order.Find(Listed[i]->Widget);
				if (Index == Previous + 1 || (Index > Previous && !bStrict && !Listed[i]->bNew)) continue;
				Order.Remove(Listed[i]->Widget);
				Order.Insert(Listed[i]->Widget, Order.Find(Listed[i - 1]->Widget) + 1);
			}
			// Front to back, so each child is only ever moved towards the front.
			for (int32 i = 0; i < Order.Num(); ++i)
			{
				if (Pair.Key->GetChildAt(i) != Order[i]) Pair.Key->ShiftChild(i, Order[i]);
			}
		}
	}

	void WriteTree(UWidgetBlueprint* BP, const FJsonValues& Specs, const FJsonValues& Deletes, bool bReplace, FProblems& Problems, int32& Created, TArray<FString>& Deleted)
	{
		UWidgetTree* Tree = BP->WidgetTree;
		TMap<FString, UWidget*> Existing; // FString keys ignore case, as widget names do
		Tree->ForEachWidget([&](UWidget* Widget) { Existing.Add(Widget->GetName(), Widget); });

		TArray<FItem> Items;
		TMap<FString, UWidget*> Listed;
		for (const TSharedPtr<FJsonValue>& V : Specs)
		{
			FItem Item;
			Item.Spec = V->AsObject();
			FString Name, ClassName, In, Why;
			if (!Item.Spec.IsValid() || !Item.Spec->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty())
			{
				Problems.Add(Item.Spec, TEXT("a widget has no name"));
				continue;
			}
			Item.Spec->TryGetStringField(TEXT("class"), ClassName);
			Item.Spec->TryGetStringField(TEXT("parent"), Item.Parent);
			if (Item.Spec->TryGetStringField(TEXT("in"), In)) Item.InSlot = FName(*In);
			if (Listed.Contains(Name))
			{
				Problems.Add(Item.Spec, FString::Printf(TEXT("'%s' is in the text twice"), *Name));
				continue;
			}
			UWidget* Found = Existing.FindRef(Name);
			ReleaseName(Tree, Name, Found != nullptr);
			UClass* Class = ClassName.IsEmpty() ? nullptr : FindWidgetClass(ClassName, Why);
			if (!ClassName.IsEmpty() && !Class) Problems.Add(Item.Spec, Why);
			else if (Found)
			{
				Item.Widget = Found;
				if (Class && Class != Found->GetClass())
				{
					Problems.Add(Item.Spec, FString::Printf(TEXT("'%s' is a %s, not a %s. A widget cannot change class: give the new one another name"), *Name, *ClassLabel(Found->GetClass()), *ClassName));
				}
			}
			else if (!Class) Problems.Add(Item.Spec, FString::Printf(TEXT("there is no widget '%s'. To make one, write its class, like %s: TextBlock"), *Name, *Name));
			else if (!FName::IsValidXName(Name, FString(INVALID_OBJECTNAME_CHARACTERS)) || Name.Contains(TEXT(" ")))
			{
				Problems.Add(Item.Spec, FString::Printf(TEXT("'%s' is not a usable widget name"), *Name));
			}
			else if (StaticFindObjectFast(nullptr, Tree, FName(*Name)) || (BP->SkeletonGeneratedClass && FindFProperty<FProperty>(BP->SkeletonGeneratedClass, *Name)
				&& !FindFProperty<FProperty>(BP->ParentClass, *Name))) // a parent's BindWidget variable is meant to be matched by name
			{
				Problems.Add(Item.Spec, FString::Printf(TEXT("the name '%s' is already used by a variable or animation of this Blueprint"), *Name));
			}
			else if (TSet<const UClass*> Seen; Uses(Class, BP, Seen))
			{
				Problems.Add(Item.Spec, FString::Printf(TEXT("%s is or contains this Widget Blueprint, so it cannot be placed inside it"), *ClassName));
			}
			else
			{
				Item.bNew = true;
				Item.Widget = Tree->ConstructWidget<UWidget>(Class, FName(*Name));
				BP->WidgetVariableNameToGuidMap.Remove(Item.Widget->GetFName()); // left behind by an older delete
				BP->OnVariableAdded(Item.Widget->GetFName());
				++Created;
			}
			Listed.Add(Name, Item.Widget);
			Items.Add(Item);
		}

		TArray<UWidget*> ToRemove;
		for (const TSharedPtr<FJsonValue>& V : Deletes)
		{
			const TSharedPtr<FJsonObject> Spec = V->AsObject();
			FString Name;
			if (Spec.IsValid()) Spec->TryGetStringField(TEXT("name"), Name);
			if (!Existing.Contains(Name)) Problems.Add(Spec, FString::Printf(TEXT("there is no widget '%s' to delete"), *Name));
			else if (Listed.Contains(Name)) Problems.Add(Spec, FString::Printf(TEXT("'%s' is both deleted and used in the text"), *Name));
			else ToRemove.AddUnique(Existing[Name]);
		}
		if (Problems.Items.Num()) return; // every widget has to exist before any is moved
		if (bReplace)
		{
			for (const auto& Pair : Existing) if (!Listed.Contains(Pair.Key)) ToRemove.AddUnique(Pair.Value);
		}

		// Widgets the text keeps may sit inside one that goes: take them out first, they are attached again below.
		TSet<UWidget*> Keep;
		for (const FItem& Item : Items) Keep.Add(Item.Widget);
		for (UWidget* Gone : ToRemove)
		{
			TArray<UWidget*> Inside;
			UWidgetTree::GetChildWidgets(Gone, Inside);
			for (UWidget* W : Inside) if (Keep.Contains(W)) Detach(Tree, W);
		}
		for (UWidget* Gone : ToRemove)
		{
			if (Gone->GetOuter() == Tree) Remove(BP, Gone, Deleted); // else it already went along with its parent
		}
		// Everything that moves leaves its old place first, so that moves can trade places: wrapping the top widget, or
		// giving a Size Box another child while its old one goes elsewhere.
		for (const FItem& Item : Items)
		{
			if (Item.bNew || (!bReplace && Item.Parent.IsEmpty() && Item.InSlot.IsNone())) continue;
			UWidget* Parent = Item.Parent.IsEmpty() ? nullptr : Listed.FindRef(Item.Parent);
			const FPlace Now = PlaceOf(Tree, Item.Widget);
			UObject* Holder = Now.Panel ? static_cast<UObject*>(Now.Panel) : Now.Host;
			UObject* Wanted = Parent || Item.InSlot.IsNone() ? static_cast<UObject*>(Parent) : Tree;
			if (Holder != Wanted || Now.HostSlot != Item.InSlot) Detach(Tree, Item.Widget);
		}

		for (const FItem& Item : Items)
		{
			// A patch may name an existing widget without its parents, only to change it or add to it.
			const bool bAnchor = !bReplace && !Item.bNew && Item.Parent.IsEmpty() && Item.InSlot.IsNone() && Tree->RootWidget != Item.Widget;
			UWidget* Parent = Item.Parent.IsEmpty() ? nullptr : Listed.FindRef(Item.Parent);
			FString Why = !Item.Parent.IsEmpty() && !Parent ? FString::Printf(TEXT("its parent '%s' is not in the text"), *Item.Parent)
				: bAnchor ? FString() : Attach(BP, Item, Parent);
			if (!Why.IsEmpty())
			{
				Problems.Add(Item.Spec, Why);
				continue;
			}
			const TSharedPtr<FJsonObject>* Props = nullptr;
			const TSharedPtr<FJsonObject>* SlotProps = nullptr;
			Item.Spec->TryGetObjectField(TEXT("props"), Props);
			Item.Spec->TryGetObjectField(TEXT("slot"), SlotProps);
			Why = ImportProps(Item.Widget, Props ? *Props : nullptr, bReplace);
			if (!Why.IsEmpty()) Problems.Add(Item.Spec, Why);
			if (Item.Widget->Slot)
			{
				Why = ImportProps(Item.Widget->Slot, SlotProps ? *SlotProps : nullptr, bReplace);
				if (!Why.IsEmpty()) Problems.Add(Item.Spec, TEXT("slot: ") + Why);
			}
			else if (SlotProps && (*SlotProps)->Values.Num()) Problems.Add(Item.Spec, TEXT("slot(...) only works on a widget inside a panel"));
		}
		if (Problems.Items.Num() == 0) Reorder(Items, bReplace);
	}

	// ---------------- writing an animation ----------------

	void WriteAnimation(UWidgetBlueprint* BP, const TSharedPtr<FJsonObject>& Json, FProblems& Problems)
	{
		const FString Name = Json->GetStringField(TEXT("animation"));
		UWidgetTree* Tree = BP->WidgetTree;
		const TObjectPtr<UWidgetAnimation>* Found = BP->Animations.FindByPredicate([&](const UWidgetAnimation* A) { return A && A->GetName().Equals(Name, ESearchCase::IgnoreCase); });
		UWidgetAnimation* Anim = Found ? Found->Get() : nullptr;

		if (Json->GetBoolField(TEXT("remove")))
		{
			if (!Anim)
			{
				Problems.Add(nullptr, FString::Printf(TEXT("there is no animation '%s'"), *Name));
				return;
			}
			Anim->SetFlags(RF_Transactional);
			Anim->Modify();
			BP->Animations.Remove(Anim);
			BP->OnVariableRemoved(Anim->GetFName());
			Anim->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors);
			return;
		}

		const bool bNew = !Anim;
		if (bNew)
		{
			ReleaseName(BP, Name, false);
			if (!FName::IsValidXName(Name, FString(INVALID_OBJECTNAME_CHARACTERS)) || Name.Contains(TEXT(" ")) || FindObject<UObject>(BP, *Name) || Tree->FindWidget(FName(*Name))
				|| (BP->SkeletonGeneratedClass && FindFProperty<FProperty>(BP->SkeletonGeneratedClass, *Name) && !FindFProperty<FProperty>(BP->ParentClass, *Name)))
			{
				Problems.Add(nullptr, FString::Printf(TEXT("'%s' is not a usable name, or something in this Blueprint already has it"), *Name));
				return;
			}
			Anim = NewObject<UWidgetAnimation>(BP, FName(*Name), RF_Transactional);
			Anim->SetDisplayLabel(Name);
			Anim->MovieScene = NewObject<UMovieScene>(Anim, FName(*Name), RF_Transactional);
			Anim->MovieScene->SetDisplayRate(FFrameRate(60, 1));
			BP->Animations.Add(Anim);
			BP->WidgetVariableNameToGuidMap.Remove(Anim->GetFName());
			BP->OnVariableAdded(Anim->GetFName());
		}
		UMovieScene* Scene = Anim->MovieScene;
		for (UObject* Object : { static_cast<UObject*>(Anim), static_cast<UObject*>(Scene) })
		{
			Object->SetFlags(RF_Transactional);
			Object->Modify();
		}
		const FFrameRate Ticks = Scene->GetTickResolution();
		if (!bNew && Json->GetBoolField(TEXT("replace")))
		{
			TArray<FGuid> Guids;
			for (const FMovieSceneBinding& Binding : const_cast<const UMovieScene*>(Scene)->GetBindings()) Guids.Add(Binding.GetObjectGuid());
			for (const FGuid& Guid : Guids) Scene->RemovePossessable(Guid);
			Anim->AnimationBindings.Empty();
		}

		double Last = bNew || Json->GetBoolField(TEXT("replace")) ? 0.0 : Anim->GetEndTime();
		for (const TSharedPtr<FJsonValue>& V : Json->GetArrayField(TEXT("tracks")))
		{
			const TSharedPtr<FJsonObject> Spec = V->AsObject();
			const FString WidgetName = Spec->GetStringField(TEXT("widget"));
			FString Path = Spec->GetStringField(TEXT("property"));
			const FString Label = WidgetName + TEXT(".") + Path;
			const bool bSlot = Path.RemoveFromStart(TEXT("Slot."));
			const bool bSelf = WidgetName == TEXT("self");
			UWidget* Widget = bSelf ? Cast<UWidget>(BP->GeneratedClass->GetDefaultObject()) : Tree->FindWidget(FName(*WidgetName));
			UObject* Target = Widget && bSlot ? static_cast<UObject*>(Widget->Slot) : Widget;
			if (!Target)
			{
				Problems.Add(nullptr, FString::Printf(TEXT("%s: %s"), *Label, Widget ? TEXT("this widget is not in a panel, so it has no slot") : TEXT("there is no such widget ('self' is the whole Widget Blueprint)")));
				continue;
			}
			const void* Value = nullptr;
			const FProperty* Prop = ResolvePath(Target, Path, Value);
			FTrackKind Kind;
			if (!Prop || !KindOf(Prop, Value, Kind))
			{
				TArray<FString> Usable;
				for (TFieldIterator<FProperty> It(Target->GetClass()); It; ++It)
				{
					FTrackKind Ignored;
					if (IsTextProperty(*It) && KindOf(*It, It->ContainerPtrToValuePtr<void>(Target), Ignored)) Usable.Add(It->GetName());
				}
				Problems.Add(nullptr, FString::Printf(TEXT("%s: %s. Can be animated here: %s"), *Label, Prop ? TEXT("this kind of value cannot be animated") : TEXT("no such property"), *FString::Join(Usable, TEXT(", "))));
				continue;
			}

			// For a slot, WidgetName is still the widget; SlotWidgetName only has to be set (see FindRuntimeObject).
			const FName BoundName = bSelf ? BP->GetFName() : Widget->GetFName();
			const FName SlotName = bSlot ? Target->GetFName() : NAME_None;
			FWidgetAnimationBinding* Bound = Anim->AnimationBindings.FindByPredicate([&](const FWidgetAnimationBinding& B)
			{
				return bSelf ? B.bIsRootWidget : !B.bIsRootWidget && B.SlotWidgetName.IsNone() != bSlot && B.WidgetName == BoundName;
			});
			if (!Bound)
			{
				Bound = &Anim->AnimationBindings.AddDefaulted_GetRef();
				Bound->WidgetName = BoundName;
				Bound->SlotWidgetName = SlotName;
				Bound->bIsRootWidget = bSelf;
				Bound->AnimationGuid = Scene->AddPossessable(bSlot ? WidgetName + TEXT(".Slot") : BoundName.ToString(), Target->GetClass());
			}
			for (UMovieSceneTrack* Old : Scene->FindTracks(UMovieScenePropertyTrack::StaticClass(), Bound->AnimationGuid))
			{
				if (CastChecked<UMovieScenePropertyTrack>(Old)->GetPropertyPath().ToString() == Path) Scene->RemoveTrack(*Old);
			}
			UMovieScenePropertyTrack* Track = CastChecked<UMovieScenePropertyTrack>(Scene->AddTrack(Kind.Class, Bound->AnimationGuid));
			Track->SetPropertyNameAndPath(Prop->GetFName(), Path);
			UMovieSceneSection* Section = Track->CreateNewSection();
			Section->SetRange(TRange<FFrameNumber>::All());
			Track->AddSection(*Section);
			const TArray<FMovieSceneFloatChannel*> Curves = CurvesOf(Section, Track);
			if (Curves.Num() != Kind.Channels.Num())
			{
				Problems.Add(nullptr, FString::Printf(TEXT("%s: this engine version has %d curves for it, %d were expected"), *Label, Curves.Num(), Kind.Channels.Num()));
				continue;
			}
			for (int32 c = 0; c < Curves.Num(); ++c) Curves[c]->SetDefault(Kind.Current[c]);
			for (const auto& Pair : Spec->GetObjectField(TEXT("channels"))->Values)
			{
				const FString ChannelName(*Pair.Key);
				const int32 c = Kind.Channels.IndexOfByPredicate([&](const TCHAR* N) { return ChannelName.Equals(N, ESearchCase::IgnoreCase); });
				if (c == INDEX_NONE)
				{
					TArray<FString> Names;
					for (const TCHAR* N : Kind.Channels) Names.Add(N);
					Problems.Add(nullptr, FString::Printf(TEXT("%s: no channel '%s'. Channels: %s"), *Label, *ChannelName, *FString::Join(Names, TEXT(", "))));
					continue;
				}
				for (const TSharedPtr<FJsonValue>& K : Pair.Value->AsArray())
				{
					const TSharedPtr<FJsonObject> Key = K->AsObject();
					double Time = 0, Number = 0;
					FString Ease;
					if (!Key.IsValid() || !Key->TryGetNumberField(TEXT("time"), Time) || !Key->TryGetNumberField(TEXT("value"), Number) || Time < 0)
					{
						Problems.Add(nullptr, FString::Printf(TEXT("%s: every key needs a time (0 or later) and a value"), *Label));
						break;
					}
					Key->TryGetStringField(TEXT("ease"), Ease);
					const FFrameNumber Frame = Ticks.AsFrameTime(Time).RoundToFrame();
					if (Ease == TEXT("linear")) Curves[c]->AddLinearKey(Frame, (float)Number);
					else if (Ease == TEXT("hold")) Curves[c]->AddConstantKey(Frame, (float)Number);
					else Curves[c]->AddCubicKey(Frame, (float)Number, RCTM_Auto);
					Last = FMath::Max(Last, Time);
				}
				Curves[c]->AutoSetTangents();
			}
		}
		double Length = 0;
		if (!Json->TryGetNumberField(TEXT("length"), Length)) Length = Last;
		if (Length <= 0)
		{
			Problems.Add(nullptr, TEXT("the animation would have no length: give 'length', or a key after time 0"));
			return;
		}
		Scene->SetPlaybackRange(TRange<FFrameNumber>(FFrameNumber(0), Ticks.AsFrameTime(Length).RoundToFrame()));
		FMovieSceneEditorData& View = Scene->GetEditorData();
		View.WorkStart = 0.0;
		View.WorkEnd = Length;
		View.ViewStart = -0.1 * Length;
		View.ViewEnd = 1.1 * Length;
	}
}

// ============================================================
// Handlers
// ============================================================

void FBlueprintMCPServer::GuardedWidgetEdit(UWidgetBlueprint* BP, const FString& Title, bool bDryRun,
	TFunctionRef<void(TArray<TSharedPtr<FJsonValue>>&)> Edit, const TSharedRef<FJsonObject>& Result)
{
	using namespace BPMCPWidgetText;

	// CLAUDE-NOTE: a commandlet has no undo buffer; lend it one for this call only (see HandleApplyGraphSpec).
	const bool bTemporaryUndo = !GEditor->Trans;
	if (bTemporaryUndo) GEditor->Trans = GEditor->CreateTrans();
	ON_SCOPE_EXIT
	{
		if (bTemporaryUndo)
		{
			GEditor->Trans->Reset(FText::FromString(TEXT("Widget edit finished")));
			GEditor->Trans = nullptr;
		}
	};

	TArray<FString> ErrorsBefore, Errors, Warnings, Ignored;
	const bool bWasDirty = BP->GetPackage()->IsDirty();
	if (BP->Status != BS_UpToDate && BP->Status != BS_UpToDateWithWarnings) BPMCPGraphText::Compile(BP, ErrorsBefore, Ignored);
	const TSharedRef<FJsonObject> BeforeSpec = Fingerprint(BP);
	const FString Before = JsonToString(BeforeSpec);
	const FGuid PreviousTransaction = GEditor->Trans->GetUndoContext(false).TransactionId;

	TArray<TSharedPtr<FJsonValue>> Problems;
	GEditor->BeginTransaction(FText::FromString(Title));
	Remember(BP);
	Edit(Problems);
	GEditor->EndTransaction();

	// CLAUDE-NOTE: compile only after the transaction has closed, or old widget classes stay alive in the undo
	// buffer and end in a fatal "World Leak". That is also why these endpoints are not in MutationEndpoints.
	const bool bChanged = Problems.Num() > 0 || JsonToString(Fingerprint(BP)) != Before;
	if (bChanged && Problems.Num() == 0)
	{
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
		BPMCPGraphText::Compile(BP, Errors, Warnings);
	}
	const bool bOk = Problems.Num() == 0 && Errors.Num() <= ErrorsBefore.Num();
	bool bRestored = true, bSaved = false;
	if (!bOk || bDryRun || !bChanged)
	{
		// Only undo what is ours: an empty transaction is not on the stack, and the one below it is the user's.
		if (GEditor->Trans->GetUndoContext(false).TransactionId != PreviousTransaction) bRestored = GEditor->UndoTransaction(/*bCanRedo=*/false);
		if (bChanged)
		{
			Repair(BP, BeforeSpec->GetArrayField(TEXT("tree")));
			TArray<FString> RestoreErrors;
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			BPMCPGraphText::Compile(BP, RestoreErrors, Ignored);
			bRestored = bRestored && RestoreErrors.Num() <= ErrorsBefore.Num();
		}
		const FString After = JsonToString(Fingerprint(BP));
		if (After != Before)
		{
			bRestored = false;
			UE_LOG(LogTemp, Warning, TEXT("BlueprintMCP: widget undo mismatch.\nBefore: %s\nAfter: %s"), *Before, *After);
		}
		if (bRestored && !bWasDirty) BP->GetPackage()->SetDirtyFlag(false);
	}
	else bSaved = SaveBlueprintPackage(BP);

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: %s in '%s'%s: %s, %d problems, %d compile errors"), *Title, *BP->GetName(),
		bDryRun ? TEXT(" (dry run)") : TEXT(""), bOk ? TEXT("ok") : TEXT("rolled back"), Problems.Num(), Errors.Num());
	Result->SetBoolField(TEXT("success"), bOk && bRestored && (bDryRun || !bChanged || bSaved));
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("changed"), bChanged);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetBoolField(TEXT("restored"), bRestored);
	Result->SetStringField(TEXT("blueprint"), BP->GetPathName());
	Result->SetArrayField(TEXT("problems"), Problems);
	Result->SetArrayField(TEXT("compileErrors"), Strings(Errors));
	Result->SetArrayField(TEXT("compileWarnings"), Strings(Warnings));
	Result->SetNumberField(TEXT("compileErrorsBefore"), ErrorsBefore.Num());
}

FString FBlueprintMCPServer::HandleGetWidgetSpec(const TMap<FString, FString>& Params)
{
	using namespace BPMCPWidgetText;
	FString Error;
	const FString Name = Params.FindRef(TEXT("blueprint"));
	if (Name.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: blueprint"));
	UWidgetBlueprint* BP = LoadWidgetBlueprintByName(Name, Error);
	if (!BP || !BP->WidgetTree) return MakeErrorJson(BP ? FString(TEXT("This Widget Blueprint has no widget tree")) : Error);
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("blueprint"), BP->GetPathName());
	Result->SetStringField(TEXT("parent"), BP->ParentClass ? ClassLabel(BP->ParentClass) : FString());
	Result->SetArrayField(TEXT("widgets"), ExportTree(BP));
	Result->SetArrayField(TEXT("animations"), ExportAnimations(BP));
	Result->SetArrayField(TEXT("inheritedSlots"), Strings(InheritedSlots(BP)));
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleApplyWidgetSpec(const FString& Body)
{
	using namespace BPMCPWidgetText;
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Name, Mode = TEXT("patch"), Error;
	bool bDryRun = false;
	Json->TryGetStringField(TEXT("blueprint"), Name);
	Json->TryGetStringField(TEXT("mode"), Mode);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	if (Name.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: blueprint"));
	if (Mode != TEXT("patch") && Mode != TEXT("replace")) return MakeErrorJson(TEXT("mode must be 'patch' or 'replace'"));
	const FJsonValues Empty;
	const FJsonValues* Specs = &Empty;
	const FJsonValues* Deletes = &Empty;
	Json->TryGetArrayField(TEXT("widgets"), Specs);
	Json->TryGetArrayField(TEXT("deletes"), Deletes);
	// An empty "replace" would wipe the layout; that is far more likely to be a mistake than a request.
	if (Specs->Num() == 0 && Deletes->Num() == 0) return MakeErrorJson(TEXT("Nothing to write: the text has no widgets"));
	UWidgetBlueprint* BP = LoadWidgetBlueprintByName(Name, Error);
	if (!BP || !BP->WidgetTree) return MakeErrorJson(BP ? FString(TEXT("This Widget Blueprint has no widget tree")) : Error);
	Error = NotNow();
	if (!Error.IsEmpty()) return MakeErrorJson(Error);

	int32 Created = 0;
	TArray<FString> Deleted;
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	GuardedWidgetEdit(BP, TEXT("Write widget text"), bDryRun, [&](FJsonValues& Out)
	{
		FProblems Problems;
		WriteTree(BP, *Specs, *Deletes, Mode == TEXT("replace"), Problems, Created, Deleted);
		Out = Problems.Items;
	}, Result);
	Result->SetNumberField(TEXT("created"), Created);
	Result->SetArrayField(TEXT("deleted"), Strings(Deleted));
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleWriteWidgetAnimation(const FString& Body)
{
	using namespace BPMCPWidgetText;
	TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Name, Animation, Error;
	Json->TryGetStringField(TEXT("blueprint"), Name);
	Json->TryGetStringField(TEXT("animation"), Animation);
	if (Name.IsEmpty() || Animation.IsEmpty()) return MakeErrorJson(TEXT("Missing required fields: blueprint, animation"));
	bool bDryRun = false, bFlag = false;
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	for (const TCHAR* Flag : { TEXT("remove"), TEXT("replace") }) if (!Json->TryGetBoolField(Flag, bFlag)) Json->SetBoolField(Flag, false);
	if (!Json->HasTypedField<EJson::Array>(TEXT("tracks"))) Json->SetArrayField(TEXT("tracks"), FJsonValues());
	for (const TSharedPtr<FJsonValue>& V : Json->GetArrayField(TEXT("tracks")))
	{
		const TSharedPtr<FJsonObject> Track = V->AsObject();
		if (!Track.IsValid() || !Track->HasTypedField<EJson::String>(TEXT("widget")) || !Track->HasTypedField<EJson::String>(TEXT("property")) || !Track->HasTypedField<EJson::Object>(TEXT("channels")))
		{
			return MakeErrorJson(TEXT("Every track needs widget, property and channels"));
		}
	}
	UWidgetBlueprint* BP = LoadWidgetBlueprintByName(Name, Error);
	if (!BP || !BP->WidgetTree) return MakeErrorJson(BP ? FString(TEXT("This Widget Blueprint has no widget tree")) : Error);
	Error = NotNow();
	if (!Error.IsEmpty()) return MakeErrorJson(Error);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	GuardedWidgetEdit(BP, TEXT("Write widget animation"), bDryRun, [&](FJsonValues& Out)
	{
		FProblems Problems;
		WriteAnimation(BP, Json, Problems);
		Out = Problems.Items;
	}, Result);
	Result->SetArrayField(TEXT("animations"), ExportAnimations(BP));
	return JsonToString(Result);
}
