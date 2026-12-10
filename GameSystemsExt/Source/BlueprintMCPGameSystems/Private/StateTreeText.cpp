// StateTree as text: read, write (all or nothing) and the list of node types.
//
// CLAUDE-NOTE (2026-12-10): the same contract as behavior trees in the core plugin. The text is the whole tree; a
// line with the #id it was read with keeps that state, node or transition (and so the bindings that point at it); a
// write is first done on a copy and compiled there, and the asset is only changed when the copy compiled. The editor
// data is edited (UStateTreeEditorData), never the compiled tree. Line order under a state does not matter for the
// kinds, only within one kind: "if" lines are the enter conditions, "task" lines the tasks, "on" lines the
// transitions (an "if" under an "on" is a condition of that transition), other lines are child states.
// A value that starts with @ is a binding: @Parameters.Speed, @Actor (a context object of the schema),
// @NodeName.Property or @#id.Property (another node).

#include "GameSystemsShared.h"
#include "StateTree.h"
#include "StateTreeEditorData.h"
#include "StateTreeState.h"
#include "StateTreeEditorNode.h"
#include "StateTreeSchema.h"
#include "StateTreeFactory.h"
#include "StateTreeEditingSubsystem.h"
#include "StateTreeCompilerLog.h"
#include "StateTreeNodeBase.h"
#include "StateTreeTaskBase.h"
#include "StateTreeConditionBase.h"
#include "StateTreeEvaluatorBase.h"
#include "StateTreeExecutionTypes.h"
#include "Blueprint/StateTreeTaskBlueprintBase.h"
#include "Blueprint/StateTreeConditionBlueprintBase.h"
#include "Blueprint/StateTreeEvaluatorBlueprintBase.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/InstancedStruct.h"
#include "PropertyBindingPath.h"
#include "GameplayTagContainer.h"
#include "GameplayTagsManager.h"
#include "Logging/TokenizedMessage.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EditorAssetLibrary.h"
#include "ScopedTransaction.h"
#include "Editor.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectIterator.h"
#include "UObject/Package.h"

namespace BPMCPGameSystems
{
namespace
{
	enum class EKind : uint8 { Task, Condition, Evaluator };

	const UScriptStruct* BaseOf(EKind Kind)
	{
		return Kind == EKind::Task ? FStateTreeTaskBase::StaticStruct() : Kind == EKind::Condition ? FStateTreeConditionBase::StaticStruct() : FStateTreeEvaluatorBase::StaticStruct();
	}
	const UScriptStruct* WrapperOf(EKind Kind)
	{
		return Kind == EKind::Task ? FStateTreeBlueprintTaskWrapper::StaticStruct() : Kind == EKind::Condition ? FStateTreeBlueprintConditionWrapper::StaticStruct() : FStateTreeBlueprintEvaluatorWrapper::StaticStruct();
	}
	const UClass* BlueprintBaseOf(EKind Kind)
	{
		return Kind == EKind::Task ? UStateTreeTaskBlueprintBase::StaticClass() : Kind == EKind::Condition ? UStateTreeConditionBlueprintBase::StaticClass() : UStateTreeEvaluatorBlueprintBase::StaticClass();
	}
	const TCHAR* WordOf(EKind Kind) { return Kind == EKind::Task ? TEXT("task") : Kind == EKind::Condition ? TEXT("condition") : TEXT("evaluator"); }
	const TCHAR* SuffixOf(EKind Kind) { return Kind == EKind::Task ? TEXT("Task") : Kind == EKind::Condition ? TEXT("Condition") : TEXT("Evaluator"); }

	// CLAUDE-NOTE: duplicating a StateTree gives every state, node and transition a new ID (UStateTreeEditorData::
	// PostDuplicate -> DuplicateIDs). While the tryout copy is written, this maps its IDs back to the ones of the asset,
	// so the #ids of the text find their things in the copy and a dry run reads back with the asset's ids.
	const TMap<FGuid, FGuid>* GOriginalIds = nullptr;
	FString Id8(const FGuid& Id)
	{
		const FGuid* Original = GOriginalIds ? GOriginalIds->Find(Id) : nullptr;
		return (Original ? *Original : Id).ToString(EGuidFormats::Digits).Left(8).ToLower();
	}

	/** The node structs of one kind, by the name they are written with: StateTreeDelayTask -> Delay (the full name works too). */
	struct FNodeTypes
	{
		TMap<FString, const UScriptStruct*> ByLabel;
		TMap<const UScriptStruct*, FString> Labels;

		explicit FNodeTypes(EKind Kind)
		{
			const UScriptStruct* Base = BaseOf(Kind);
			TMap<FString, int32> Count;
			TArray<const UScriptStruct*> All;
			for (TObjectIterator<UScriptStruct> It; It; ++It)
			{
				if (*It == Base || !It->IsChildOf(Base) || It->HasMetaData(TEXT("Hidden")) || *It == WrapperOf(Kind)) continue;
				All.Add(*It);
				Count.FindOrAdd(Short(*It, Kind))++;
			}
			All.Sort([](const UScriptStruct& A, const UScriptStruct& B) { return A.GetName() < B.GetName(); });
			for (const UScriptStruct* Struct : All)
			{
				const FString Brief = Short(Struct, Kind);
				const bool bBriefOk = Count[Brief] == 1 && !Brief.IsEmpty();
				Labels.Add(Struct, bBriefOk ? Brief : Struct->GetName());
				ByLabel.Add(Struct->GetName(), Struct);
				if (bBriefOk) ByLabel.Add(Brief, Struct);
			}
		}

		static FString Short(const UScriptStruct* Struct, EKind Kind)
		{
			FString Name = Struct->GetName();
			Name.RemoveFromStart(TEXT("StateTree"), ESearchCase::CaseSensitive);
			Name.RemoveFromEnd(SuffixOf(Kind), ESearchCase::CaseSensitive);
			return Name;
		}
	};

	struct FTypes
	{
		FNodeTypes Task{ EKind::Task }, Condition{ EKind::Condition }, Evaluator{ EKind::Evaluator };
		const FNodeTypes& Of(EKind Kind) const { return Kind == EKind::Task ? Task : Kind == EKind::Condition ? Condition : Evaluator; }
	};

	/** The class of a Blueprint node in its wrapper struct (TaskClass, ConditionClass, EvaluatorClass). */
	FClassProperty* WrappedClassProperty(const UScriptStruct* Struct)
	{
		for (TFieldIterator<FClassProperty> It(Struct, EFieldIteratorFlags::ExcludeSuper); It; ++It) return *It;
		return nullptr;
	}
	bool IsWrapper(const UScriptStruct* Struct)
	{
		return Struct == FStateTreeBlueprintTaskWrapper::StaticStruct() || Struct == FStateTreeBlueprintConditionWrapper::StaticStruct() || Struct == FStateTreeBlueprintEvaluatorWrapper::StaticStruct();
	}
	UClass* WrappedClass(const FStateTreeEditorNode& Node)
	{
		const UScriptStruct* Struct = Node.Node.GetScriptStruct();
		if (!Struct || !IsWrapper(Struct)) return nullptr;
		return Cast<UClass>(WrappedClassProperty(Struct)->GetObjectPropertyValue_InContainer(Node.Node.GetMemory()));
	}

	FString LabelOf(const FStateTreeEditorNode& Node, EKind Kind, const FTypes& Types)
	{
		const UScriptStruct* Struct = Node.Node.GetScriptStruct();
		if (!Struct) return TEXT("(empty)");
		if (const UClass* Class = WrappedClass(Node)) return ClassLabel(Class);
		const FString* Label = Types.Of(Kind).Labels.Find(Struct);
		return Label ? *Label : Struct->GetName();
	}

	struct FView
	{
		const UStruct* Struct = nullptr;
		void* Memory = nullptr;
		UObject* Object = nullptr;
		explicit operator bool() const { return Struct && Memory; }
	};
	FView InstanceOf(FStateTreeEditorNode& Node)
	{
		if (Node.InstanceObject) return { Node.InstanceObject->GetClass(), Node.InstanceObject.Get(), Node.InstanceObject.Get() };
		if (Node.Instance.IsValid()) return { Node.Instance.GetScriptStruct(), Node.Instance.GetMutableMemory(), nullptr };
		return {};
	}
	FView StructOf(FStateTreeEditorNode& Node)
	{
		if (Node.Node.IsValid()) return { Node.Node.GetScriptStruct(), Node.Node.GetMutableMemory(), nullptr };
		return {};
	}

	/** A fresh value of the same type, to compare with and to reset to. */
	struct FFresh
	{
		FInstancedStruct Struct;
		const void* Memory = nullptr;
		explicit FFresh(const FView& View)
		{
			if (View.Object) Memory = View.Object->GetClass()->GetDefaultObject();
			else if (const UScriptStruct* Type = Cast<UScriptStruct>(View.Struct))
			{
				Struct.InitializeAs(Type);
				Memory = Struct.GetMemory();
			}
		}
	};

	bool Has(const UStruct* Struct, const FString& Name)
	{
		for (TFieldIterator<FProperty> It(Struct); It; ++It) if (It->GetAuthoredName() == Name && IsTextProperty(*It, EScope::Template)) return true;
		return false;
	}

	/** Only the listed properties: the ones given are set, the others go back to default. */
	FString ImportListed(const UStruct* Struct, void* Container, const void* Defaults, UObject* Owner, const TSharedPtr<FJsonObject>& Props, TConstArrayView<const TCHAR*> Allowed, TConstArrayView<const TCHAR*> Other)
	{
		TArray<FString> Known;
		for (const TCHAR* Name : Allowed) if (Struct->FindPropertyByName(Name)) Known.Add(Name);
		const TSharedRef<FJsonObject> Given = MakeShared<FJsonObject>();
		if (Props.IsValid())
		{
			for (const auto& Pair : Props->Values)
			{
				const FString Key(*Pair.Key);
				if (Other.ContainsByPredicate([&](const TCHAR* Name) { return Key == Name; })) continue;
				if (!Known.Contains(Key))
				{
					TArray<FString> All = Known;
					for (const TCHAR* Name : Other) All.Add(Name);
					return FString::Printf(TEXT("there is no property '%s' here. It has: %s"), *Key, *FString::Join(All, TEXT(", ")));
				}
				Given->SetField(Key, Pair.Value);
			}
		}
		for (const FString& Name : Known)
		{
			if (!Given->HasField(Name)) Struct->FindPropertyByName(*Name)->CopyCompleteValue_InContainer(Container, Defaults);
		}
		return ImportProps(Struct, Container, Defaults, Owner, Given, /*bReplace=*/false, EScope::Template);
	}

	TSharedRef<FJsonObject> ExportListed(const UStruct* Struct, const void* Container, const void* Defaults, const UObject* Owner, TConstArrayView<const TCHAR*> Allowed)
	{
		const TSharedRef<FJsonObject> All = ExportProps(Struct, Container, Defaults, Owner, EScope::Template);
		const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		for (const TCHAR* Name : Allowed) if (All->HasField(Name)) Out->SetField(Name, All->TryGetField(Name));
		return Out;
	}

	const TCHAR* const StateProps[] = { TEXT("Type"), TEXT("SelectionBehavior"), TEXT("TasksCompletion"), TEXT("Tag"), TEXT("Description"), TEXT("bEnabled"), TEXT("Weight"),
		TEXT("bHasCustomTickRate"), TEXT("CustomTickRate"), TEXT("LinkedAsset") };
	const TCHAR* const StateOther[] = { TEXT("Linked") };
	const TCHAR* const TransitionProps[] = { TEXT("Priority"), TEXT("bDelayTransition"), TEXT("DelayDuration"), TEXT("DelayRandomVariance"), TEXT("bTransitionEnabled") };
	const TCHAR* const TransitionOther[] = { TEXT("Event") };

	// ---------------- names of triggers and targets ----------------

	FString TriggerLabel(EStateTreeTransitionTrigger Trigger)
	{
		FString Name = StaticEnum<EStateTreeTransitionTrigger>()->GetNameStringByValue(static_cast<int64>(Trigger));
		if (!Name.RemoveFromStart(TEXT("OnState"))) Name.RemoveFromStart(TEXT("On"));
		return Name;
	}
	bool FindTrigger(const FString& Label, EStateTreeTransitionTrigger& Out)
	{
		const UEnum* Enum = StaticEnum<EStateTreeTransitionTrigger>();
		for (const FString& Name : { TEXT("OnState") + Label, TEXT("On") + Label, Label })
		{
			const int64 Value = Enum->GetValueByNameString(Name);
			if (Value != INDEX_NONE && Value != static_cast<int64>(EStateTreeTransitionTrigger::MAX) && Value != 0)
			{
				Out = static_cast<EStateTreeTransitionTrigger>(Value);
				return true;
			}
		}
		return false;
	}
	FString TargetLabel(EStateTreeTransitionType Type)
	{
		FString Name = StaticEnum<EStateTreeTransitionType>()->GetNameStringByValue(static_cast<int64>(Type));
		if (Type != EStateTreeTransitionType::GotoState) Name.RemoveFromEnd(TEXT("State"));
		return Name;
	}
	bool FindTarget(const FString& Label, EStateTreeTransitionType& Out)
	{
		const UEnum* Enum = StaticEnum<EStateTreeTransitionType>();
		for (const FString& Name : { Label, Label + TEXT("State") })
		{
			const int64 Value = Enum->GetValueByNameString(Name);
			if (Value != INDEX_NONE && Value != static_cast<int64>(EStateTreeTransitionType::GotoState) && !Enum->HasMetaData(TEXT("Hidden"), Enum->GetIndexByValue(Value))
				&& Name != TEXT("NotSet"))
			{
				Out = static_cast<EStateTreeTransitionType>(Value);
				return true;
			}
		}
		return false;
	}

	// ---------------- the tree as it is ----------------

	UStateTreeEditorData* DataOf(const UStateTree* Tree) { return Tree ? Cast<UStateTreeEditorData>(Tree->EditorData) : nullptr; }

	void AllStates(const TArray<TObjectPtr<UStateTreeState>>& From, TArray<UStateTreeState*>& Out)
	{
		for (UStateTreeState* State : From)
		{
			if (!State) continue;
			Out.Add(State);
			AllStates(State->Children, Out);
		}
	}

	bool OneTask(const UStateTreeEditorData* Data) { return Data->Schema && !Data->Schema->AllowMultipleTasks(); }

	/** Every node of the tree with what it is. */
	void AllNodes(UStateTreeEditorData* Data, TFunctionRef<void(FStateTreeEditorNode&, EKind)> Visit)
	{
		for (FStateTreeEditorNode& Node : Data->Evaluators) Visit(Node, EKind::Evaluator);
		for (FStateTreeEditorNode& Node : Data->GlobalTasks) Visit(Node, EKind::Task);
		TArray<UStateTreeState*> States;
		AllStates(Data->SubTrees, States);
		for (UStateTreeState* State : States)
		{
			for (FStateTreeEditorNode& Node : State->EnterConditions) Visit(Node, EKind::Condition);
			if (OneTask(Data)) { if (State->SingleTask.Node.IsValid()) Visit(State->SingleTask, EKind::Task); }
			else for (FStateTreeEditorNode& Node : State->Tasks) Visit(Node, EKind::Task);
			for (FStateTreeTransition& Transition : State->Transitions) for (FStateTreeEditorNode& Node : Transition.Conditions) Visit(Node, EKind::Condition);
		}
	}

	/** The IDs of a copy -> the IDs of what it was copied from (same things, same order). */
	TMap<FGuid, FGuid> OriginalIds(UStateTreeEditorData* Copy, UStateTreeEditorData* Original)
	{
		TMap<FGuid, FGuid> Out;
		TArray<UStateTreeState*> A, B;
		AllStates(Copy->SubTrees, A);
		AllStates(Original->SubTrees, B);
		if (A.Num() != B.Num()) return Out;
		for (int32 i = 0; i < A.Num(); i++)
		{
			Out.Add(A[i]->ID, B[i]->ID);
			for (int32 t = 0; t < A[i]->Transitions.Num() && t < B[i]->Transitions.Num(); t++) Out.Add(A[i]->Transitions[t].ID, B[i]->Transitions[t].ID);
		}
		TArray<FGuid> NA, NB;
		AllNodes(Copy, [&](FStateTreeEditorNode& Node, EKind) { NA.Add(Node.ID); });
		AllNodes(Original, [&](FStateTreeEditorNode& Node, EKind) { NB.Add(Node.ID); });
		for (int32 i = 0; i < NA.Num() && i < NB.Num(); i++) Out.Add(NA[i], NB[i]);
		return Out;
	}

	FName NameOf(const FStateTreeEditorNode& Node)
	{
		const FStateTreeNodeBase* Base = Node.Node.GetPtr<FStateTreeNodeBase>();
		return Base ? Base->Name : NAME_None;
	}

	/** What a binding can read from, by the name it is written with. */
	struct FSources
	{
		TMap<FGuid, FString> Labels;
		TMap<FString, FGuid> ByLabel;
		TArray<FString> Shown;

		explicit FSources(UStateTreeEditorData* Data)
		{
			Add(Data->GetRootParametersGuid(), TEXT("Parameters"), true);
			if (Data->Schema) for (const FStateTreeExternalDataDesc& Desc : Data->Schema->GetContextDataDescs()) Add(Desc.ID, Desc.Name.ToString(), true);
			TMap<FName, int32> Count;
			AllNodes(Data, [&](FStateTreeEditorNode& Node, EKind) { Count.FindOrAdd(NameOf(Node))++; });
			AllNodes(Data, [&](FStateTreeEditorNode& Node, EKind)
			{
				const FName Name = NameOf(Node);
				const bool bNamed = !Name.IsNone() && Count[Name] == 1 && !ByLabel.Contains(Name.ToString());
				ByLabel.Add(TEXT("#") + Id8(Node.ID), Node.ID);
				if (bNamed) Add(Node.ID, Name.ToString(), true);
				else Labels.Add(Node.ID, TEXT("#") + Id8(Node.ID));
			});
		}
		void Add(const FGuid& Id, const FString& Label, bool bShow)
		{
			Labels.Add(Id, Label);
			ByLabel.Add(Label, Id);
			if (bShow) Shown.Add(Label);
		}
		FString LabelOf(const FGuid& Id) const
		{
			const FString* Label = Labels.Find(Id);
			return Label ? *Label : TEXT("#") + Id.ToString(EGuidFormats::Digits).ToLower();
		}
		bool Find(const FString& Label, FGuid& Out) const
		{
			if (const FGuid* Id = ByLabel.Find(Label)) { Out = *Id; return true; }
			return Label.Len() == 33 && Label.StartsWith(TEXT("#")) && FGuid::Parse(Label.Mid(1), Out);
		}
	};

	TSharedRef<FJsonObject> Line(int32 Depth, const TCHAR* Kind, const FString& Class, const FString& Id)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetNumberField(TEXT("depth"), Depth);
		Out->SetStringField(TEXT("kind"), Kind);
		Out->SetStringField(TEXT("class"), Class);
		Out->SetStringField(TEXT("id"), Id);
		return Out;
	}

	TSharedRef<FJsonObject> DescribeNode(UStateTreeEditorData* Data, FStateTreeEditorNode& Node, EKind Kind, const TCHAR* Word, int32 Depth, const FTypes& Types, const FSources& Sources)
	{
		TSharedRef<FJsonObject> Out = Line(Depth, Word, LabelOf(Node, Kind, Types), Id8(Node.ID));
		TSharedRef<FJsonObject> Props = MakeShared<FJsonObject>();
		if (const FView Instance = InstanceOf(Node))
		{
			const FFresh Fresh(Instance);
			Props = ExportProps(Instance.Struct, Instance.Memory, Fresh.Memory, Instance.Object ? Instance.Object : Data, EScope::Template);
		}
		if (const FView Struct = StructOf(Node))
		{
			const FFresh Fresh(Struct);
			const TSharedRef<FJsonObject> Own = ExportProps(Struct.Struct, Struct.Memory, Fresh.Memory, Data, EScope::Template);
			const FClassProperty* Wrapped = IsWrapper(Cast<UScriptStruct>(Struct.Struct)) ? WrappedClassProperty(Cast<UScriptStruct>(Struct.Struct)) : nullptr;
			for (const auto& Pair : Own->Values)
			{
				const FString Key(*Pair.Key);
				if (!Props->HasField(Key) && !(Wrapped && Key == Wrapped->GetAuthoredName())) Props->SetField(Key, Pair.Value);
			}
		}
		for (const FStateTreePropertyPathBinding& Binding : Data->GetPropertyEditorBindings()->GetBindings())
		{
			if (Binding.GetTargetPath().GetStructID() != Node.ID) continue;
			const FString From = Binding.GetSourcePath().ToString();
			Props->SetStringField(Binding.GetTargetPath().ToString(), TEXT("@") + Sources.LabelOf(Binding.GetSourcePath().GetStructID()) + (From.IsEmpty() ? TEXT("") : TEXT(".") + From));
		}
		if (Props->Values.Num()) Out->SetObjectField(TEXT("props"), Props);
		return Out;
	}

	void DescribeState(UStateTreeEditorData* Data, UStateTreeState* State, int32 Depth, const FTypes& Types, const FSources& Sources, const TMap<FName, int32>& NameCount, FJsonValues& Out)
	{
		TSharedRef<FJsonObject> Self = Line(Depth, TEXT("node"), State->Name.ToString(), Id8(State->ID));
		const TSharedRef<FJsonObject> Props = ExportListed(UStateTreeState::StaticClass(), State, UStateTreeState::StaticClass()->GetDefaultObject(), State, StateProps);
		if (State->Type == EStateTreeStateType::Linked && State->LinkedSubtree.ID.IsValid())
		{
			const UStateTreeState* Target = Data->GetStateByID(State->LinkedSubtree.ID);
			Props->SetStringField(TEXT("Linked"), Target && NameCount.FindRef(Target->Name) == 1 ? Target->Name.ToString() : TEXT("#") + Id8(State->LinkedSubtree.ID));
		}
		if (Props->Values.Num()) Self->SetObjectField(TEXT("props"), Props);
		Out.Add(MakeShared<FJsonValueObject>(Self));

		for (FStateTreeEditorNode& Node : State->EnterConditions) Out.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, Node, EKind::Condition, TEXT("if"), Depth + 1, Types, Sources)));
		if (OneTask(Data)) { if (State->SingleTask.Node.IsValid()) Out.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, State->SingleTask, EKind::Task, TEXT("task"), Depth + 1, Types, Sources))); }
		else for (FStateTreeEditorNode& Node : State->Tasks) Out.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, Node, EKind::Task, TEXT("task"), Depth + 1, Types, Sources)));
		const FStateTreeTransition Fresh;
		for (FStateTreeTransition& Transition : State->Transitions)
		{
			TSharedRef<FJsonObject> On = Line(Depth + 1, TEXT("on"), TriggerLabel(Transition.Trigger), Id8(Transition.ID));
			const TSharedRef<FJsonObject> Values = ExportListed(FStateTreeTransition::StaticStruct(), &Transition, &Fresh, Data, TransitionProps);
			if (Transition.RequiredEvent.Tag.IsValid()) Values->SetStringField(TEXT("Event"), Transition.RequiredEvent.Tag.ToString());
			if (Values->Values.Num()) On->SetObjectField(TEXT("props"), Values);
			FString Target = TargetLabel(Transition.State.LinkType);
			if (Transition.State.LinkType == EStateTreeTransitionType::GotoState)
			{
				const UStateTreeState* To = Data->GetStateByID(Transition.State.ID);
				Target = To && NameCount.FindRef(To->Name) == 1 ? To->Name.ToString() : TEXT("#") + Id8(Transition.State.ID);
				if (!To) On->SetArrayField(TEXT("notes"), Strings({ TEXT("PROBLEM the state it goes to is gone") }));
			}
			On->SetStringField(TEXT("target"), Target);
			Out.Add(MakeShared<FJsonValueObject>(On));
			for (FStateTreeEditorNode& Node : Transition.Conditions) Out.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, Node, EKind::Condition, TEXT("if"), Depth + 2, Types, Sources)));
		}
		for (UStateTreeState* Child : State->Children) if (Child) DescribeState(Data, Child, Depth + 1, Types, Sources, NameCount, Out);
	}

	FString TypeLabel(const FPropertyBagPropertyDesc& Desc)
	{
		const FString Type = StaticEnum<EPropertyBagPropertyType>()->GetNameStringByValue(static_cast<int64>(Desc.ValueType));
		if (Desc.ValueType == EPropertyBagPropertyType::Int32) return TEXT("Int");
		if (Desc.ValueType == EPropertyBagPropertyType::Class || Desc.ValueType == EPropertyBagPropertyType::SoftObject || Desc.ValueType == EPropertyBagPropertyType::SoftClass)
		{
			return Type + TEXT(":") + GetNameSafe(Desc.ValueTypeObject);
		}
		return Desc.ValueTypeObject ? Desc.ValueTypeObject->GetName() : Type;
	}

	void Describe(UStateTree* Tree, const TSharedRef<FJsonObject>& Result)
	{
		UStateTreeEditorData* Data = DataOf(Tree);
		const FTypes Types;
		const FSources Sources(Data);
		Result->SetStringField(TEXT("schema"), Data->Schema ? Data->Schema->GetClass()->GetName() : TEXT(""));
		Result->SetBoolField(TEXT("ready"), Tree->IsReadyToRun());

		FJsonValues Parameters, Context, Nodes;
		const FInstancedPropertyBag& Bag = Data->GetRootParametersPropertyBag();
		if (const UPropertyBag* Struct = Bag.GetPropertyBagStruct())
		{
			for (const FPropertyBagPropertyDesc& Desc : Struct->GetPropertyDescs())
			{
				TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Desc.Name.ToString());
				P->SetStringField(TEXT("type"), TypeLabel(Desc));
				const TValueOrError<FString, EPropertyBagResult> Value = Bag.GetValueSerializedString(Desc.Name);
				if (Value.IsValid()) P->SetStringField(TEXT("value"), Value.GetValue());
				Parameters.Add(MakeShared<FJsonValueObject>(P));
			}
		}
		if (Data->Schema)
		{
			for (const FStateTreeExternalDataDesc& Desc : Data->Schema->GetContextDataDescs())
			{
				TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
				C->SetStringField(TEXT("name"), Desc.Name.ToString());
				C->SetStringField(TEXT("type"), GetNameSafe(Desc.Struct));
				Context.Add(MakeShared<FJsonValueObject>(C));
			}
		}
		for (FStateTreeEditorNode& Node : Data->Evaluators) Nodes.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, Node, EKind::Evaluator, TEXT("evaluator"), 0, Types, Sources)));
		for (FStateTreeEditorNode& Node : Data->GlobalTasks) Nodes.Add(MakeShared<FJsonValueObject>(DescribeNode(Data, Node, EKind::Task, TEXT("global"), 0, Types, Sources)));
		TArray<UStateTreeState*> States;
		AllStates(Data->SubTrees, States);
		TMap<FName, int32> NameCount;
		for (const UStateTreeState* State : States) NameCount.FindOrAdd(State->Name)++;
		for (UStateTreeState* Root : Data->SubTrees) if (Root) DescribeState(Data, Root, 0, Types, Sources, NameCount, Nodes);
		Result->SetArrayField(TEXT("parameters"), Parameters);
		Result->SetArrayField(TEXT("context"), Context);
		Result->SetArrayField(TEXT("nodes"), Nodes);
	}

	// ---------------- writing ----------------

	struct FLine
	{
		int32 Number = 0, Parent = -1;
		FString Kind, Class, Id, Target;
		TSharedPtr<FJsonObject> Props;
	};

	struct FPendingBinding { int32 Line; FGuid Node; FString Target, Source; };

	struct FWriter
	{
		UStateTreeEditorData* Data;
		FProblems& Problems;
		const FTypes Types;
		TMap<FString, UStateTreeState*> OldStates;
		TMap<FString, FStateTreeEditorNode> OldNodes;
		TMap<FString, EKind> OldKinds;
		TMap<FString, FStateTreeTransition> OldTransitions;
		TSet<FString> Used;
		TSet<FGuid> NodeIds;
		TArray<FPendingBinding> Bindings;
		int32 Created = 0;

		FWriter(UStateTreeEditorData* InData, FProblems& InProblems) : Data(InData), Problems(InProblems)
		{
			TArray<UStateTreeState*> States;
			AllStates(Data->SubTrees, States);
			for (UStateTreeState* State : States)
			{
				OldStates.Add(Id8(State->ID), State);
				for (const FStateTreeTransition& Transition : State->Transitions) OldTransitions.Add(Id8(Transition.ID), Transition);
			}
			AllNodes(Data, [&](FStateTreeEditorNode& Node, EKind Kind)
			{
				OldNodes.Add(Id8(Node.ID), Node);
				OldKinds.Add(Id8(Node.ID), Kind);
				NodeIds.Add(Node.ID);
			});
		}

		bool Claim(const FLine& L)
		{
			if (Used.Contains(L.Id))
			{
				Problems.Add(L.Number, FString::Printf(TEXT("#%s is used twice"), *L.Id));
				return false;
			}
			Used.Add(L.Id);
			return true;
		}

		void MoveTo(UObject* Object, UObject* Outer)
		{
			if (Object && Object->GetOuter() != Outer) Object->Rename(nullptr, Outer, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		}

		/** The struct (and for a Blueprint node its class) that a name stands for. */
		bool Resolve(const FLine& L, EKind Kind, const UScriptStruct*& Struct, UClass*& Class)
		{
			Class = nullptr;
			if (const UScriptStruct* const* Found = Types.Of(Kind).ByLabel.Find(L.Class))
			{
				Struct = *Found;
			}
			else if ((Class = FindClass(L.Class, BlueprintBaseOf(Kind))) != nullptr && !Class->HasAnyClassFlags(CLASS_Abstract))
			{
				Struct = WrapperOf(Kind);
			}
			else
			{
				Problems.Add(L.Number, FString::Printf(TEXT("'%s' is not a %s. state_tree_nodes lists them; a Blueprint one is written by its asset path"), *L.Class, WordOf(Kind)));
				return false;
			}
			if (Data->Schema && !(Class ? Data->Schema->IsClassAllowed(Class) : Data->Schema->IsStructAllowed(Struct)))
			{
				Problems.Add(L.Number, FString::Printf(TEXT("%s cannot be used in a tree with the schema %s"), *L.Class, *Data->Schema->GetClass()->GetName()));
				return false;
			}
			return true;
		}

		bool MakeNode(const FLine& L, EKind Kind, UObject* Outer, FStateTreeEditorNode& Node)
		{
			const UScriptStruct* Struct = nullptr;
			UClass* Class = nullptr;
			if (!L.Id.IsEmpty())
			{
				const FStateTreeEditorNode* Old = OldNodes.Find(L.Id);
				if (!Old || OldKinds[L.Id] != Kind)
				{
					Problems.Add(L.Number, FString::Printf(TEXT("there is no %s #%s in this tree. Leave the #id out to make a new one"), WordOf(Kind), *L.Id));
					return false;
				}
				if (!Claim(L)) return false;
				Node = *Old;
				if (LabelOf(Node, Kind, Types) != L.Class && !(Resolve(L, Kind, Struct, Class) && Struct == Node.Node.GetScriptStruct() && Class == WrappedClass(Node)))
				{
					Problems.Add(L.Number, FString::Printf(TEXT("#%s is a %s. To change what it is, leave the #id out (that makes a new one)"), *L.Id, *LabelOf(Node, Kind, Types)));
					return false;
				}
				MoveTo(Node.InstanceObject, Outer);
			}
			else
			{
				if (!Resolve(L, Kind, Struct, Class)) return false;
				Node = FStateTreeEditorNode();
				Node.ID = FGuid::NewGuid();
				Node.Node.InitializeAs(Struct);
				if (Class) WrappedClassProperty(Struct)->SetObjectPropertyValue_InContainer(Node.Node.GetMutableMemory(), Class);
#if UE_VERSION_OLDER_THAN(5, 7, 0)
				const UStruct* InstanceType = Node.Node.Get<FStateTreeNodeBase>().GetInstanceDataType();
				if (const UScriptStruct* InstanceStruct = Cast<UScriptStruct>(InstanceType)) Node.Instance.InitializeAs(InstanceStruct);
				else if (const UClass* InstanceClass = Cast<UClass>(InstanceType)) Node.InstanceObject = NewObject<UObject>(Outer, InstanceClass, NAME_None, RF_Transactional);
#else
				Node.ReallocInstanceData(Outer); // also the execution runtime data of 5.7+
#endif
				NodeIds.Add(Node.ID);
				Created++;
			}

			// Values: what is in the node's data, then what is on the node itself. "@..." is a binding.
			const TSharedRef<FJsonObject> OfInstance = MakeShared<FJsonObject>(), OfStruct = MakeShared<FJsonObject>();
			const FView Instance = InstanceOf(Node), Own = StructOf(Node);
			const FClassProperty* Wrapped = IsWrapper(Cast<UScriptStruct>(Own.Struct)) ? WrappedClassProperty(Cast<UScriptStruct>(Own.Struct)) : nullptr;
			if (L.Props.IsValid())
			{
				for (const auto& Pair : L.Props->Values)
				{
					const FString Key(*Pair.Key);
					const FString Value = Pair.Value->AsString();
					if (Value.StartsWith(TEXT("@"))) Bindings.Add({ L.Number, Node.ID, Key, Value.Mid(1) });
					else if (Instance && Has(Instance.Struct, Key)) OfInstance->SetField(Key, Pair.Value);
					else if (Has(Own.Struct, Key) && !(Wrapped && Key == Wrapped->GetAuthoredName())) OfStruct->SetField(Key, Pair.Value);
					else
					{
						Problems.Add(L.Number, FString::Printf(TEXT("%s has no property '%s'. It has: %s; %s"), *L.Class, *Key,
							Instance ? *ListProps(Instance.Struct, EScope::Template) : TEXT("(no data)"), *ListProps(Own.Struct, EScope::Template)));
						return false;
					}
				}
			}
			FString Why;
			if (Instance)
			{
				const FFresh Fresh(Instance);
				Why = ImportProps(Instance.Struct, Instance.Memory, Fresh.Memory, Instance.Object ? Instance.Object : Outer, OfInstance, /*bReplace=*/true, EScope::Template);
			}
			if (Why.IsEmpty())
			{
				const FFresh Fresh(Own);
				Why = ImportProps(Own.Struct, Own.Memory, Fresh.Memory, Outer, OfStruct, /*bReplace=*/true, EScope::Template);
				// Going back to default also empties the class of a Blueprint node.
				if (Wrapped && Class == nullptr) Class = Cast<UClass>(Wrapped->GetObjectPropertyValue_InContainer(OldNodes.Contains(L.Id) ? OldNodes[L.Id].Node.GetMemory() : Own.Memory));
				if (Wrapped && Class) Wrapped->SetObjectPropertyValue_InContainer(Own.Memory, Class);
			}
			if (!Why.IsEmpty())
			{
				Problems.Add(L.Number, Why);
				return false;
			}
			return true;
		}
	};

	/** Make the tree what the text says. On a problem the tree is left half done: only for a copy, or after a copy went through. */
	void Write(UStateTree* Tree, const TArray<FLine>& Lines, const FJsonValues* Parameters, FProblems& Problems, int32& Created, TArray<FString>& Removed)
	{
		UStateTreeEditorData* Data = DataOf(Tree);
		Data->Modify();
		FWriter W(Data, Problems);

		// 0. Parameters (when given, the list is the whole list).
		if (Parameters)
		{
			FInstancedPropertyBag& Bag = const_cast<FInstancedPropertyBag&>(Data->GetRootParametersPropertyBag());
			TSet<FName> Kept;
			for (const TSharedPtr<FJsonValue>& Item : *Parameters)
			{
				const TSharedPtr<FJsonObject> P = Item->AsObject();
				FString Name, Type, Value;
				if (!P.IsValid() || !P->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty()) { Problems.Add(0, TEXT("a parameter needs a name")); continue; }
				P->TryGetStringField(TEXT("type"), Type);
				const FPropertyBagPropertyDesc* Existing = Bag.FindPropertyDescByName(*Name);
				if (!Type.IsEmpty() && !(Existing && TypeLabel(*Existing) == Type))
				{
					EPropertyBagPropertyType ValueType = EPropertyBagPropertyType::None;
					const UObject* TypeObject = nullptr;
					const int64 Basic = StaticEnum<EPropertyBagPropertyType>()->GetValueByNameString(Type == TEXT("Int") ? TEXT("Int32") : Type);
					FString Of;
					if (Type.Split(TEXT(":"), &Type, &Of))
					{
						ValueType = static_cast<EPropertyBagPropertyType>(StaticEnum<EPropertyBagPropertyType>()->GetValueByNameString(Type));
						TypeObject = FindClass(Of, UObject::StaticClass());
						if (!TypeObject || (ValueType != EPropertyBagPropertyType::Class && ValueType != EPropertyBagPropertyType::SoftClass && ValueType != EPropertyBagPropertyType::SoftObject)) ValueType = EPropertyBagPropertyType::None;
					}
					else if (Basic != INDEX_NONE && Basic > 0 && Basic <= static_cast<int64>(EPropertyBagPropertyType::Text)) ValueType = static_cast<EPropertyBagPropertyType>(Basic);
					else if ((TypeObject = FindFirstObject<UScriptStruct>(*Type, EFindFirstObjectOptions::NativeFirst)) != nullptr) ValueType = EPropertyBagPropertyType::Struct;
					else if ((TypeObject = FindFirstObject<UEnum>(*Type, EFindFirstObjectOptions::NativeFirst)) != nullptr) ValueType = EPropertyBagPropertyType::Enum;
					else if ((TypeObject = FindClass(Type, UObject::StaticClass())) != nullptr) ValueType = EPropertyBagPropertyType::Object;
					if (ValueType == EPropertyBagPropertyType::None)
					{
						Problems.Add(0, FString::Printf(TEXT("parameter %s: '%s' is not a type. Use Bool, Int, Int64, Float, Double, Name, String, Text, a struct (Vector, GameplayTag), an enum, a class (Actor) or Class:Actor"), *Name, *P->GetStringField(TEXT("type"))));
						continue;
					}
					if (Existing) Bag.RemovePropertyByName(*Name);
					Bag.AddProperty(*Name, ValueType, TypeObject);
				}
				else if (!Existing)
				{
					Problems.Add(0, FString::Printf(TEXT("parameter %s: a new parameter needs a type"), *Name));
					continue;
				}
				Kept.Add(*Name);
				if (P->TryGetStringField(TEXT("value"), Value) && Bag.SetValueSerializedString(*Name, Value) != EPropertyBagResult::Success)
				{
					Problems.Add(0, FString::Printf(TEXT("parameter %s: '%s' is not a value for it"), *Name, *Value));
				}
			}
			TArray<FName> Gone;
			if (const UPropertyBag* Struct = Bag.GetPropertyBagStruct()) for (const FPropertyBagPropertyDesc& Desc : Struct->GetPropertyDescs()) if (!Kept.Contains(Desc.Name)) Gone.Add(Desc.Name);
			for (const FName& Name : Gone) Bag.RemovePropertyByName(Name);
		}

		// 1. States, in the order written.
		TArray<UStateTreeState*> LineState;
		LineState.SetNumZeroed(Lines.Num());
		TArray<UStateTreeState*> Roots, States;
		for (int32 i = 0; i < Lines.Num(); i++)
		{
			const FLine& L = Lines[i];
			if (L.Kind != TEXT("node")) continue;
			UStateTreeState* Parent = L.Parent >= 0 ? LineState[L.Parent] : nullptr;
			if (L.Parent >= 0 && !Parent)
			{
				if (Lines[L.Parent].Kind == TEXT("node")) continue; // its parent already failed
				Problems.Add(L.Number, FString::Printf(TEXT("the state %s is under a '%s' line. A state goes under a state, or at the top"), *L.Class, *Lines[L.Parent].Kind));
				continue;
			}
			UObject* Outer = Parent ? static_cast<UObject*>(Parent) : Data;
			UStateTreeState* State = nullptr;
			if (!L.Id.IsEmpty())
			{
				State = W.OldStates.FindRef(L.Id);
				if (!State) { Problems.Add(L.Number, FString::Printf(TEXT("there is no state #%s in this tree. Leave the #id out to make a new one"), *L.Id)); continue; }
				if (!W.Claim(L)) continue;
				State->Modify();
				W.MoveTo(State, Outer);
			}
			else
			{
				State = NewObject<UStateTreeState>(Outer, NAME_None, RF_Transactional);
				W.Created++;
			}
			State->Name = FName(*L.Class);
			const FString Why = ImportListed(UStateTreeState::StaticClass(), State, UStateTreeState::StaticClass()->GetDefaultObject(), State, L.Props, StateProps, StateOther);
			if (!Why.IsEmpty()) Problems.Add(L.Number, Why);
			State->Children.Reset();
			State->Parent = Parent;
			if (Parent) Parent->Children.Add(State);
			else Roots.Add(State);
			LineState[i] = State;
			States.Add(State);
		}
		Data->SubTrees.Reset();
		for (UStateTreeState* Root : Roots) Data->SubTrees.Add(Root);
		if (Problems.Any()) return;

		auto FindState = [&](const FString& Label) -> UStateTreeState*
		{
			UStateTreeState* Found = nullptr;
			int32 Count = 0;
			for (UStateTreeState* State : States)
			{
				if (Label.StartsWith(TEXT("#")) ? Id8(State->ID) == Label.Mid(1) : State->Name.ToString() == Label) { Found = State; Count++; }
			}
			return Count == 1 ? Found : nullptr;
		};
		for (int32 i = 0; i < Lines.Num(); i++)
		{
			UStateTreeState* State = LineState[i];
			if (!State) continue;
			FString Linked;
			if (Lines[i].Props.IsValid() && Lines[i].Props->TryGetStringField(TEXT("Linked"), Linked))
			{
				if (const UStateTreeState* To = FindState(Linked)) State->SetLinkedState(To->GetLinkToState());
				else Problems.Add(Lines[i].Number, FString::Printf(TEXT("Linked: there is not exactly one state '%s' (a state can also be written as #id)"), *Linked));
			}
			else State->LinkedSubtree = FStateTreeStateLink();
			if (State->Type == EStateTreeStateType::LinkedAsset && State->LinkedAsset) State->SetLinkedStateAsset(State->LinkedAsset);
		}

		// 2. Nodes and transitions.
		TArray<FStateTreeEditorNode> Evaluators, Globals;
		TMap<UStateTreeState*, TArray<FStateTreeEditorNode>> Tasks, Conditions;
		TMap<UStateTreeState*, TArray<FStateTreeTransition>> Transitions;
		TMap<int32, TPair<UStateTreeState*, int32>> LineTransition;
		for (int32 i = 0; i < Lines.Num(); i++)
		{
			const FLine& L = Lines[i];
			if (L.Kind == TEXT("node")) continue;
			UStateTreeState* State = L.Parent >= 0 ? LineState[L.Parent] : nullptr;
			FStateTreeEditorNode Node;
			if (L.Kind == TEXT("evaluator") || L.Kind == TEXT("global"))
			{
				if (L.Parent >= 0) { Problems.Add(L.Number, FString::Printf(TEXT("'%s' lines belong to the tree: write them at the top, not indented"), *L.Kind)); continue; }
				const bool bEvaluator = L.Kind == TEXT("evaluator");
				if (W.MakeNode(L, bEvaluator ? EKind::Evaluator : EKind::Task, Data, Node)) (bEvaluator ? Evaluators : Globals).Add(MoveTemp(Node));
			}
			else if (L.Kind == TEXT("task"))
			{
				if (!State) { Problems.Add(L.Number, TEXT("a task goes under a state ('global' is a task of the whole tree)")); continue; }
				if (W.MakeNode(L, EKind::Task, State, Node)) Tasks.FindOrAdd(State).Add(MoveTemp(Node));
			}
			else if (L.Kind == TEXT("if"))
			{
				if (State) { if (W.MakeNode(L, EKind::Condition, State, Node)) Conditions.FindOrAdd(State).Add(MoveTemp(Node)); }
				else if (const TPair<UStateTreeState*, int32>* Of = LineTransition.Find(L.Parent)) { if (W.MakeNode(L, EKind::Condition, Of->Key, Node)) Transitions[Of->Key][Of->Value].Conditions.Add(MoveTemp(Node)); }
				else if (L.Parent < 0 || Lines[L.Parent].Kind != TEXT("on")) Problems.Add(L.Number, TEXT("an 'if' goes under a state (a condition to enter it) or under an 'on' line (a condition of that transition)"));
			}
			else if (L.Kind == TEXT("on"))
			{
				if (!State) { Problems.Add(L.Number, TEXT("an 'on' line (a transition) goes under a state")); continue; }
				FStateTreeTransition Transition;
				if (!L.Id.IsEmpty())
				{
					const FStateTreeTransition* Old = W.OldTransitions.Find(L.Id);
					if (!Old) { Problems.Add(L.Number, FString::Printf(TEXT("there is no transition #%s in this tree. Leave the #id out to make a new one"), *L.Id)); continue; }
					if (!W.Claim(L)) continue;
					Transition = *Old;
					Transition.Conditions.Reset();
				}
				else
				{
					Transition.ID = FGuid::NewGuid();
					W.Created++;
				}
				if (!FindTrigger(L.Class, Transition.Trigger))
				{
					Problems.Add(L.Number, FString::Printf(TEXT("'%s' is not when a transition happens. Use Completed, Succeeded, Failed, Tick or Event"), *L.Class));
					continue;
				}
				const FStateTreeTransition Fresh;
				FString Why = ImportListed(FStateTreeTransition::StaticStruct(), &Transition, &Fresh, Data, L.Props, TransitionProps, TransitionOther), Event;
				Transition.RequiredEvent.Tag = FGameplayTag();
				if (Why.IsEmpty() && L.Props.IsValid() && L.Props->TryGetStringField(TEXT("Event"), Event))
				{
					Transition.RequiredEvent.Tag = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Event), /*ErrorIfNotFound=*/false);
					if (!Transition.RequiredEvent.Tag.IsValid()) Why = FString::Printf(TEXT("there is no gameplay tag '%s'. Add it with gameplay_tags first"), *Event);
				}
				if (!Why.IsEmpty()) { Problems.Add(L.Number, Why); continue; }
				Transition.State = FStateTreeStateLink();
				if (const UStateTreeState* To = FindState(L.Target)) Transition.State = To->GetLinkToState();
				else if (!FindTarget(L.Target, Transition.State.LinkType))
				{
					Problems.Add(L.Number, L.Target.IsEmpty() ? FString(TEXT("a transition needs where it goes: on Completed -> StateName (or Succeeded, Failed, Next, NextSelectable, None)"))
						: FString::Printf(TEXT("-> %s: there is not exactly one state with that name (a state can also be written as #id), and it is not Succeeded, Failed, Next, NextSelectable or None"), *L.Target));
					continue;
				}
				LineTransition.Add(i, TPair<UStateTreeState*, int32>(State, Transitions.FindOrAdd(State).Add(MoveTemp(Transition))));
			}
			else Problems.Add(L.Number, FString::Printf(TEXT("'%s' is not a kind of line"), *L.Kind));
		}
		if (Problems.Any()) return;

		Data->Evaluators = MoveTemp(Evaluators);
		Data->GlobalTasks = MoveTemp(Globals);
		for (int32 i = 0; i < Lines.Num(); i++)
		{
			UStateTreeState* State = LineState[i];
			if (!State) continue;
			TArray<FStateTreeEditorNode> Mine = Tasks.FindRef(State);
			State->SingleTask = FStateTreeEditorNode();
			if (OneTask(Data))
			{
				if (Mine.Num() > 1) Problems.Add(Lines[i].Number, FString::Printf(TEXT("%s has %d tasks, but a state has one task with the schema %s"), *Lines[i].Class, Mine.Num(), *Data->Schema->GetClass()->GetName()));
				if (Mine.Num() == 1) State->SingleTask = Mine[0];
				Mine.Reset();
			}
			State->Tasks = MoveTemp(Mine);
			State->EnterConditions = Conditions.FindRef(State);
			State->Transitions = Transitions.FindRef(State);
		}

		// 3. Bindings: the ones onto nodes are what the text says.
		FStateTreeEditorPropertyBindings* Editor = Data->GetPropertyEditorBindings();
		Editor->RemoveBindings([&](FPropertyBindingBinding& Binding) { return W.NodeIds.Contains(Binding.GetTargetPath().GetStructID()); });
		const FSources Sources(Data);
		for (const FPendingBinding& B : W.Bindings)
		{
			FString Label = B.Source, Rest;
			B.Source.Split(TEXT("."), &Label, &Rest);
			FGuid From;
			FPropertyBindingPath Source, Target;
			if (!Sources.Find(Label, From))
			{
				Problems.Add(B.Line, FString::Printf(TEXT("%s=@%s: there is nothing called '%s' to bind to. There is: %s, and any node as #id or by its Name"), *B.Target, *B.Source, *Label, *FString::Join(Sources.Shown, TEXT(", "))));
				continue;
			}
			if (!Source.FromString(Rest) || !Target.FromString(B.Target))
			{
				Problems.Add(B.Line, FString::Printf(TEXT("%s=@%s is not a property path"), *B.Target, *B.Source));
				continue;
			}
			Source.SetStructID(From);
			Target.SetStructID(B.Node);
			Editor->AddBinding(Source, Target);
		}

		Created = W.Created;
		for (const auto& Pair : W.OldStates) if (!W.Used.Contains(Pair.Key)) Removed.Add(Pair.Value->Name.ToString());
		for (const auto& Pair : W.OldNodes) if (!W.Used.Contains(Pair.Key)) Removed.Add(LabelOf(Pair.Value, W.OldKinds[Pair.Key], W.Types) + TEXT(" #") + Pair.Key);
		for (const auto& Pair : W.OldTransitions) if (!W.Used.Contains(Pair.Key)) Removed.Add(TEXT("on ") + TriggerLabel(Pair.Value.Trigger) + TEXT(" #") + Pair.Key);
	}

	bool Compile(UStateTree* Tree, FProblems* Problems, TArray<FString>& Warnings)
	{
		FStateTreeCompilerLog Log;
		const bool bOk = UStateTreeEditingSubsystem::CompileStateTree(Tree, Log);
		bool bSaid = false;
		for (const TSharedRef<FTokenizedMessage>& Message : Log.ToTokenizedMessages())
		{
			const FString Text = Message->ToText().ToString();
			if (Message->GetSeverity() == EMessageSeverity::Error) { if (Problems) Problems->Add(0, TEXT("does not compile: ") + Text); bSaid = true; }
			else if (Message->GetSeverity() != EMessageSeverity::Info) Warnings.Add(Text);
		}
		if (!bOk && !bSaid && Problems) Problems->Add(0, TEXT("the tree does not compile (the compiler gave no reason)"));
		return bOk;
	}

	UClass* FindSchema(const FString& Label)
	{
		UClass* Class = FindClass(Label, UStateTreeSchema::StaticClass());
		return Class && !Class->HasAnyClassFlags(CLASS_Abstract) ? Class : nullptr;
	}
	FString SchemaList()
	{
		TArray<FString> Names;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			if (It->IsChildOf(UStateTreeSchema::StaticClass()) && !It->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists)) Names.Add(It->GetName());
		}
		Names.Sort();
		return FString::Join(Names, TEXT(", "));
	}

	UStateTree* NewTree(UClass* Schema, UObject* Outer, FName Name, EObjectFlags Flags)
	{
		UStateTreeFactory* Factory = NewObject<UStateTreeFactory>();
		Factory->SetSchemaClass(Schema);
		return Cast<UStateTree>(Factory->FactoryCreateNew(UStateTree::StaticClass(), Outer, Name, Flags, nullptr, GWarn));
	}
}

FString HandleGetStateTree(const FString& Body)
{
	const TSharedPtr<FJsonObject> Json = Parse(Body);
	FString Path;
	if (!Json.IsValid() || !Json->TryGetStringField(TEXT("path"), Path) || Path.IsEmpty()) return Error(TEXT("Missing required field: path"));
	UStateTree* Tree = Load<UStateTree>(Path);
	if (!Tree) return Error(FString::Printf(TEXT("There is no StateTree at '%s'"), *Path));
	if (!DataOf(Tree)) return Error(FString::Printf(TEXT("'%s' has no editor data (a cooked asset?)"), *Path));
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("path"), Tree->GetPackage()->GetName());
	Describe(Tree, Result);
	return ToJson(Result);
}

FString HandleApplyStateTree(const FString& Body)
{
	const TSharedPtr<FJsonObject> Json = Parse(Body);
	FString Path, SchemaName;
	bool bDryRun = false;
	const FJsonValues* Nodes = nullptr;
	const FJsonValues* Parameters = nullptr;
	if (!Json.IsValid() || !Json->TryGetStringField(TEXT("path"), Path) || Path.IsEmpty()) return Error(TEXT("Missing required field: path"));
	if (!Json->TryGetArrayField(TEXT("nodes"), Nodes) || Nodes->Num() == 0) return Error(TEXT("There are no nodes: the text is empty"));
	Json->TryGetStringField(TEXT("schema"), SchemaName);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	Json->TryGetArrayField(TEXT("parameters"), Parameters);
	if (GEditor && GEditor->PlayWorld) return Error(TEXT("Play-in-editor is running. Stop it first"));

	TArray<FLine> Lines;
	for (const TSharedPtr<FJsonValue>& Item : *Nodes)
	{
		const TSharedPtr<FJsonObject> O = Item->AsObject();
		if (!O.IsValid()) return Error(TEXT("nodes must be objects"));
		FLine L;
		O->TryGetNumberField(TEXT("line"), L.Number);
		O->TryGetNumberField(TEXT("parent"), L.Parent);
		O->TryGetStringField(TEXT("kind"), L.Kind);
		O->TryGetStringField(TEXT("class"), L.Class);
		O->TryGetStringField(TEXT("id"), L.Id);
		O->TryGetStringField(TEXT("target"), L.Target);
		const TSharedPtr<FJsonObject>* Props = nullptr;
		if (O->TryGetObjectField(TEXT("props"), Props)) L.Props = *Props;
		if (L.Parent >= Lines.Num()) return Error(TEXT("a node's parent must come before it"));
		Lines.Add(MoveTemp(L));
	}

	UStateTree* Tree = Load<UStateTree>(Path);
	const bool bNew = !Tree;
	UClass* Schema = nullptr;
	if (bNew)
	{
		const FString Why = WhyNotNew(Path);
		if (!Why.IsEmpty()) return Error(Why);
		Schema = FindSchema(SchemaName);
		if (!Schema) return Error(FString::Printf(TEXT("A new StateTree needs a schema (what it runs on). '%s' is not one. There is: %s"), *SchemaName, *SchemaList()));
	}
	else
	{
		if (!DataOf(Tree)) return Error(FString::Printf(TEXT("'%s' has no editor data (a cooked asset?)"), *Path));
		const UStateTreeSchema* Has = DataOf(Tree)->Schema;
		if (!SchemaName.IsEmpty() && Has && Has->GetClass() != FindSchema(SchemaName)) return Error(FString::Printf(TEXT("'%s' has the schema %s; it cannot be changed here"), *Path, *Has->GetClass()->GetName()));
	}

	FProblems Problems;
	TArray<FString> Warnings, Removed;
	int32 Created = 0;
	bool bSaved = false;
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();

	// Tried out on a copy first, compiled there: the asset is only touched (a new one only made) when that went through.
	UStateTree* Copy = nullptr;
	{
		TGuardValue<ITransaction*> NoUndo(GUndo, nullptr);
		const FName Name = MakeUniqueObjectName(GetTransientPackage(), UStateTree::StaticClass(), TEXT("BPMCP_StateTreeTryout"));
		Copy = bNew ? NewTree(Schema, GetTransientPackage(), Name, RF_Transient) : CastChecked<UStateTree>(StaticDuplicateObject(Tree, GetTransientPackage(), Name));
		if (!Copy || !DataOf(Copy)) return Error(TEXT("The StateTree could not be set up (is the schema usable in this project?)"));
		const TMap<FGuid, FGuid> Ids = bNew ? TMap<FGuid, FGuid>() : OriginalIds(DataOf(Copy), DataOf(Tree));
		TGuardValue<const TMap<FGuid, FGuid>*> UseIds(GOriginalIds, &Ids);
		Write(Copy, Lines, Parameters, Problems, Created, Removed);
		if (!Problems.Any()) Compile(Copy, &Problems, Warnings);
		if (!Problems.Any() && bDryRun) Describe(Copy, Result);
	}
	if (!Problems.Any() && !bDryRun)
	{
		if (bNew) Tree = NewTree(Schema, CreatePackage(*Path), *FPackageName::GetShortName(Path), RF_Public | RF_Standalone | RF_Transactional);
		if (!Tree) return Error(TEXT("The StateTree could not be created"));
		FProblems Again;
		TArray<FString> Ignored;
		int32 Count = 0;
		{
			const FScopedTransaction Transaction(FText::FromString(TEXT("Edit StateTree")));
			Tree->Modify();
			Write(Tree, Lines, Parameters, Again, Count, Ignored);
		}
		Warnings.Reset();
		Compile(Tree, &Again, Warnings);
		Problems.Items.Append(Again.Items);
		if (bNew) FAssetRegistryModule::AssetCreated(Tree);
		Tree->MarkPackageDirty();
		bSaved = UEditorAssetLibrary::SaveLoadedAsset(Tree, /*bOnlyIfIsDirty=*/false);
		Describe(Tree, Result);
	}
	Copy->MarkAsGarbage();

	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: StateTree '%s'%s: %d problems"), *Path, bDryRun ? TEXT(" (dry run)") : TEXT(""), Problems.Items.Num());
	Result->SetStringField(TEXT("path"), Path);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (bDryRun || bSaved));
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetNumberField(TEXT("created"), Created);
	Result->SetArrayField(TEXT("removed"), Strings(Removed));
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetArrayField(TEXT("warnings"), Strings(Warnings));
	return ToJson(Result);
}

FString HandleListStateTreeNodes(const FString& Body)
{
	const TSharedPtr<FJsonObject> Json = Parse(Body);
	FString Filter, SchemaName;
	if (Json.IsValid())
	{
		Json->TryGetStringField(TEXT("filter"), Filter);
		Json->TryGetStringField(TEXT("schema"), SchemaName);
	}
	const UStateTreeSchema* Schema = nullptr;
	if (!SchemaName.IsEmpty())
	{
		const UClass* Class = FindSchema(SchemaName);
		if (!Class) return Error(FString::Printf(TEXT("'%s' is not a schema. There is: %s"), *SchemaName, *SchemaList()));
		Schema = GetDefault<UStateTreeSchema>(const_cast<UClass*>(Class));
	}
	const FTypes Types;
	FJsonValues Nodes;
	for (const EKind Kind : { EKind::Task, EKind::Condition, EKind::Evaluator })
	{
		for (const auto& Pair : Types.Of(Kind).Labels)
		{
			if (Schema && !Schema->IsStructAllowed(Pair.Key)) continue;
			if (!Filter.IsEmpty() && !Pair.Value.Contains(Filter) && !Pair.Key->GetName().Contains(Filter)) continue;
			TSharedRef<FJsonObject> N = MakeShared<FJsonObject>();
			N->SetStringField(TEXT("class"), Pair.Value);
			N->SetStringField(TEXT("kind"), WordOf(Kind));
			FInstancedStruct Sample(Pair.Key);
			const UStruct* Instance = Sample.Get<FStateTreeNodeBase>().GetInstanceDataType();
			N->SetStringField(TEXT("properties"), Instance ? ListProps(Instance, EScope::Template) : FString(TEXT("(no data)")));
			N->SetStringField(TEXT("settings"), ListProps(Pair.Key, EScope::Template));
			Nodes.Add(MakeShared<FJsonValueObject>(N));
		}
	}
	Nodes.Sort([](const TSharedPtr<FJsonValue>& A, const TSharedPtr<FJsonValue>& B)
	{
		const FString KA = A->AsObject()->GetStringField(TEXT("kind")), KB = B->AsObject()->GetStringField(TEXT("kind"));
		return KA != KB ? KA < KB : A->AsObject()->GetStringField(TEXT("class")) < B->AsObject()->GetStringField(TEXT("class"));
	});
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetArrayField(TEXT("nodes"), Nodes);
	Result->SetStringField(TEXT("schemas"), SchemaList());
	return ToJson(Result);
}
}
