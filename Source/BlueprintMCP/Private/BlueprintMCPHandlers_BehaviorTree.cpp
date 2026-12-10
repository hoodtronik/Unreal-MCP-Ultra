#include "BlueprintMCPServer.h"
#include "BlueprintMCPAssetEdit.h"
#include "BlueprintMCPPropertyText.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "BehaviorTree/BTCompositeNode.h"
#include "BehaviorTree/BTDecorator.h"
#include "BehaviorTree/BTService.h"
#include "BehaviorTree/BTTaskNode.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/Composites/BTComposite_SimpleParallel.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType.h"
#include "BehaviorTree/BlackboardData.h"
#include "BehaviorTree/Tasks/BTTask_RunBehavior.h"
#include "BehaviorTree/ValueOrBBKey.h"
#include "BehaviorTreeGraph.h"
#include "BehaviorTreeGraphNode.h"
#include "BehaviorTreeGraphNode_CompositeDecorator.h"
#include "BehaviorTreeGraphNode_Root.h"
#include "EdGraphSchema_BehaviorTree.h"
#include "Editor.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "ScopedTransaction.h"

// ============================================================
// Behavior trees as an outline.
//
// CLAUDE-NOTE (2026-12-10): all or nothing without an undo: the whole edit is first done on a throwaway copy of the tree,
// and the real one is only touched when that went through. The graph is edited, never the runtime tree: the runtime tree
// is rebuilt from the graph every time the asset is opened or saved, so anything written to it directly would be lost.
// A node is known by the name of its own object (#BTTask_Wait_0), which a copy keeps; node guids are renewed by copying.
// ============================================================

namespace BPMCPBehaviorTree
{
	using namespace BPMCPPropertyText;
	using namespace BPMCPAssetEdit;

	const TCHAR* NodePrefixes[] = { TEXT("BTTask_"), TEXT("BTComposite_") };
	const TCHAR* DecoratorPrefixes[] = { TEXT("BTDecorator_") };
	const TCHAR* ServicePrefixes[] = { TEXT("BTService_") };
	const TCHAR* CompositeDecorator = TEXT("Composite");

	TConstArrayView<const TCHAR*> PrefixesOf(const FString& Kind)
	{
		if (Kind == TEXT("decorator")) return DecoratorPrefixes;
		if (Kind == TEXT("service")) return ServicePrefixes;
		return NodePrefixes;
	}

	/** "BehaviorTreeGraphNode_Task" and its siblings are not exported on 5.6, so they are found by name. */
	UClass* GraphNodeClass(const TCHAR* Suffix)
	{
		UClass* Class = FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/BehaviorTreeEditor.BehaviorTreeGraphNode_%s"), Suffix));
		check(Class);
		return Class;
	}

	TArray<UEdGraphPin*> PinsOf(const UEdGraphNode* Node, EEdGraphPinDirection Direction)
	{
		return Node->Pins.FilterByPredicate([Direction](const UEdGraphPin* Pin) { return Pin->Direction == Direction; });
	}

	UBehaviorTreeGraphNode_Root* RootOf(const UEdGraph* Graph)
	{
		for (UEdGraphNode* Node : Graph->Nodes) if (UBehaviorTreeGraphNode_Root* Root = Cast<UBehaviorTreeGraphNode_Root>(Node)) return Root;
		return nullptr;
	}

	/** The editor graph, made the way the Behavior Tree editor makes it when a tree is opened for the first time. */
	UBehaviorTreeGraph* GraphOf(UBehaviorTree* Tree)
	{
		UBehaviorTreeGraph* Graph = Cast<UBehaviorTreeGraph>(Tree->BTGraph);
		const bool bWasDirty = Tree->GetPackage()->IsDirty();
		if (Graph)
		{
			Graph->OnLoaded();
			Graph->Initialize();
		}
		else
		{
			UBlackboardData* Blackboard = Tree->BlackboardAsset;
			Graph = CastChecked<UBehaviorTreeGraph>(FBlueprintEditorUtils::CreateNewGraph(Tree, TEXT("Behavior Tree"), UBehaviorTreeGraph::StaticClass(), UEdGraphSchema_BehaviorTree::StaticClass()));
			Tree->BTGraph = Graph;
			Graph->GetSchema()->CreateDefaultNodesForGraph(*Graph);
			// CLAUDE-NOTE: a new root node takes the first blackboard that happens to be loaded, whoever it belongs to.
			if (UBehaviorTreeGraphNode_Root* Root = RootOf(Graph))
			{
				Root->BlackboardAsset = Blackboard;
				Root->UpdateBlackboard();
			}
			Tree->BlackboardAsset = Blackboard;
			Graph->OnCreated();
			Graph->Initialize();
			Graph->UpdateAsset(UBehaviorTreeGraph::ClearDebuggerFlags | UBehaviorTreeGraph::KeepRebuildCounter);
		}
		if (!bWasDirty) Tree->GetPackage()->SetDirtyFlag(false);
		return Graph;
	}

	TArray<UBehaviorTreeGraphNode*> ChildrenOf(const UEdGraphNode* Node)
	{
		TArray<UBehaviorTreeGraphNode*> Out;
		for (const UEdGraphPin* Pin : PinsOf(Node, EGPD_Output))
		{
			TArray<UBehaviorTreeGraphNode*> Linked;
			for (const UEdGraphPin* Other : Pin->LinkedTo) if (UBehaviorTreeGraphNode* Child = Cast<UBehaviorTreeGraphNode>(Other->GetOwningNode())) Linked.Add(Child);
			// A tree runs its children from left to right.
			Linked.StableSort([](const UBehaviorTreeGraphNode& A, const UBehaviorTreeGraphNode& B) { return A.NodePosX == B.NodePosX ? A.NodePosY < B.NodePosY : A.NodePosX < B.NodePosX; });
			Out.Append(Linked);
		}
		return Out;
	}

	void Reach(UEdGraphNode* Node, TSet<UEdGraphNode*>& Out)
	{
		bool bSeen = false;
		Out.Add(Node, &bSeen);
		if (!bSeen) for (UBehaviorTreeGraphNode* Child : ChildrenOf(Node)) Reach(Child, Out);
	}

	FString IdOf(const UBehaviorTreeGraphNode* Node)
	{
		return Node->NodeInstance ? Node->NodeInstance->GetName() : Node->GetName();
	}

	/** Blackboard keys a node names that its blackboard does not have. */
	TArray<FString> MissingKeys(const UObject* Object, const UBlackboardData* Blackboard)
	{
		TArray<FString> Out;
		for (TFieldIterator<FStructProperty> It(Object->GetClass()); It; ++It)
		{
			const void* Value = It->ContainerPtrToValuePtr<void>(Object);
			FName Key;
			if (It->Struct == FBlackboardKeySelector::StaticStruct()) Key = static_cast<const FBlackboardKeySelector*>(Value)->SelectedKeyName;
			else if (It->Struct->IsChildOf(FValueOrBlackboardKeyBase::StaticStruct())) Key = static_cast<const FValueOrBlackboardKeyBase*>(Value)->GetKey();
			if (Key.IsNone() || (Blackboard && Blackboard->GetKeyID(Key) != FBlackboard::InvalidKey)) continue;
			Out.Add(Blackboard ? FString::Printf(TEXT("%s: the blackboard %s has no key '%s'"), *It->GetName(), *Blackboard->GetName(), *Key.ToString())
				: FString::Printf(TEXT("%s: the tree has no blackboard, so there is no key '%s'"), *It->GetName(), *Key.ToString()));
		}
		return Out;
	}

	void Export(const UBehaviorTree* Tree, UBehaviorTreeGraphNode* Node, const FString& Kind, int32 Depth, FJsonValues& Out)
	{
		if (!Node || Node->bInjectedNode) return; // comes with a Run Behavior subtree, belongs to that tree
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		TArray<FString> Notes;
		Item->SetNumberField(TEXT("depth"), Depth);
		Item->SetStringField(TEXT("kind"), Kind);
		Item->SetStringField(TEXT("id"), IdOf(Node));
		if (const UObject* Instance = Node->NodeInstance)
		{
			Item->SetStringField(TEXT("class"), ClassLabel(Instance->GetClass(), PrefixesOf(Kind)));
			Item->SetObjectField(TEXT("props"), ExportProps(Instance, EScope::Instance));
			const TArray<FString> Hidden = HiddenProps(Instance->GetClass(), Instance, Instance->GetClass()->GetDefaultObject(), EScope::Instance);
			if (Hidden.Num()) Notes.Add(TEXT("also has: ") + FString::Join(Hidden, TEXT(", ")));
			for (const FString& Key : MissingKeys(Instance, Tree->BlackboardAsset)) Notes.Add(TEXT("PROBLEM ") + Key);
		}
		else if (Node->IsA<UBehaviorTreeGraphNode_CompositeDecorator>())
		{
			Item->SetStringField(TEXT("class"), CompositeDecorator);
			Notes.Add(TEXT("decorators joined with AND/OR/NOT; can be kept and moved, not edited: ") + Node->GetDescription().ToString().Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\n"), TEXT(" ")));
		}
		else
		{
			Item->SetStringField(TEXT("class"), TEXT("Unknown"));
			Notes.Add(TEXT("PROBLEM its class could not be loaded"));
		}
		if (!Node->ErrorMessage.IsEmpty()) Notes.Add(TEXT("PROBLEM ") + Node->ErrorMessage);
		if (Notes.Num()) Item->SetArrayField(TEXT("notes"), Strings(Notes));
		Out.Add(MakeShared<FJsonValueObject>(Item));
		for (UBehaviorTreeGraphNode* Sub : Node->Decorators) Export(Tree, Sub, TEXT("decorator"), Depth + 1, Out);
		for (UBehaviorTreeGraphNode* Sub : Node->Services) Export(Tree, Sub, TEXT("service"), Depth + 1, Out);
		for (UBehaviorTreeGraphNode* Child : ChildrenOf(Node)) Export(Tree, Child, TEXT("node"), Depth + 1, Out);
	}

	void Describe(UBehaviorTree* Tree, const TSharedRef<FJsonObject>& Result)
	{
		UBehaviorTreeGraph* Graph = GraphOf(Tree);
		FJsonValues Nodes;
		TSet<UEdGraphNode*> Reached;
		if (UBehaviorTreeGraphNode_Root* Root = RootOf(Graph))
		{
			for (UBehaviorTreeGraphNode* Top : ChildrenOf(Root)) Export(Tree, Top, TEXT("node"), 0, Nodes);
			Reach(Root, Reached);
		}
		int32 Loose = 0;
		for (UEdGraphNode* Node : Graph->Nodes) Loose += Node && Node->IsA<UBehaviorTreeGraphNode>() && !Reached.Contains(Node);
		Result->SetStringField(TEXT("blackboard"), Tree->BlackboardAsset ? Tree->BlackboardAsset->GetOutermost()->GetName() : FString());
		Result->SetArrayField(TEXT("nodes"), Nodes);
		Result->SetNumberField(TEXT("unconnected"), Loose);
	}

	struct FItem
	{
		int32 Line = 0;
		int32 Parent = INDEX_NONE;
		FString Kind;
		TSharedPtr<FJsonObject> Props;
		UBehaviorTreeGraphNode* Node = nullptr;
		TArray<int32> Children;
	};

	struct FKnown
	{
		UBehaviorTreeGraphNode* Node = nullptr;
		FString Kind;
		UEdGraphNode* Owner = nullptr;
	};

	/** Children centred under their parent, left to right. Returns the X of this node. */
	double Arrange(TArray<FItem>& Items, int32 Index, double Y, double& NextX)
	{
		FItem& Item = Items[Index];
		const double Below = Y + 130 + 60 * Item.Node->SubNodes.Num();
		double First = 0, Last = 0;
		for (int32 i = 0; i < Item.Children.Num(); ++i)
		{
			Last = Arrange(Items, Item.Children[i], Below, NextX);
			if (i == 0) First = Last;
		}
		if (Item.Children.Num() == 0)
		{
			First = Last = NextX;
			NextX += 320;
		}
		Item.Node->NodePosX = FMath::RoundToInt((First + Last) / 2);
		Item.Node->NodePosY = FMath::RoundToInt(Y);
		return (First + Last) / 2;
	}

	/** Make the graph match the lines. Stops after the first stage that found problems: the copy is then thrown away. */
	void Write(UBehaviorTree* Tree, const FJsonValues& Lines, bool bSetBlackboard, UBlackboardData* Blackboard, FProblems& Problems, int32& Created, TArray<FString>& Removed)
	{
		UBehaviorTreeGraph* Graph = GraphOf(Tree);
		UBehaviorTreeGraphNode_Root* Root = RootOf(Graph);
		if (!Root)
		{
			Problems.Add(0, TEXT("the tree has no root node"));
			return;
		}
		Tree->Modify();
		Graph->Modify();
		Root->Modify();
		if (bSetBlackboard)
		{
			Root->BlackboardAsset = Blackboard;
			Root->UpdateBlackboard();
			Tree->BlackboardAsset = Blackboard;
		}

		TSet<UEdGraphNode*> Before;
		Reach(Root, Before);
		TMap<FString, FKnown> Known;
		auto Know = [&Known](UBehaviorTreeGraphNode* Node, const TCHAR* Kind, UEdGraphNode* Owner)
		{
			Node->Modify();
			if (Node->NodeInstance) Node->NodeInstance->Modify();
			Known.Add(IdOf(Node), { Node, Kind, Owner });
		};
		for (UEdGraphNode* Any : Graph->Nodes)
		{
			UBehaviorTreeGraphNode* Node = Cast<UBehaviorTreeGraphNode>(Any);
			if (!Node || Node == Root) continue;
			Know(Node, TEXT("node"), Node);
			for (UBehaviorTreeGraphNode* Sub : Node->Decorators) if (Sub && !Sub->bInjectedNode) Know(Sub, TEXT("decorator"), Node);
			for (UBehaviorTreeGraphNode* Sub : Node->Services) if (Sub) Know(Sub, TEXT("service"), Node);
		}

		// 1. Find or make every node.
		Graph->LockUpdates();
		ON_SCOPE_EXIT { if (Graph->IsLocked()) Graph->UnlockUpdates(); };
		TArray<FItem> Items;
		TSet<UEdGraphNode*> Used;
		for (const TSharedPtr<FJsonValue>& Value : Lines)
		{
			const TSharedPtr<FJsonObject> Spec = Value->AsObject();
			const int32 Index = Items.AddDefaulted();
			FItem& Item = Items[Index];
			FString Label, Id;
			Spec->TryGetNumberField(TEXT("line"), Item.Line);
			Spec->TryGetNumberField(TEXT("parent"), Item.Parent);
			Spec->TryGetStringField(TEXT("class"), Label);
			Spec->TryGetStringField(TEXT("id"), Id);
			if (!Spec->TryGetStringField(TEXT("kind"), Item.Kind) || Item.Kind.IsEmpty()) Item.Kind = TEXT("node");
			const TSharedPtr<FJsonObject>* Props = nullptr;
			if (Spec->TryGetObjectField(TEXT("props"), Props)) Item.Props = *Props;

			const bool bSub = Item.Kind != TEXT("node");
			const FItem* Parent = Item.Parent >= 0 && Item.Parent < Index ? &Items[Item.Parent] : nullptr;
			if (bSub && Item.Kind != TEXT("decorator") && Item.Kind != TEXT("service")) Problems.Add(Item.Line, FString::Printf(TEXT("'%s' is not 'decorator' or 'service'"), *Item.Kind));
			if (Parent && Parent->Kind != TEXT("node")) Problems.Add(Item.Line, FString::Printf(TEXT("a %s cannot have anything under it"), *Parent->Kind));
			if (!Parent && bSub) Problems.Add(Item.Line, FString::Printf(TEXT("a %s has to be indented under the node it belongs to"), *Item.Kind));
			if (!Parent && !bSub && Index > 0) Problems.Add(Item.Line, TEXT("a tree has one top node; everything else is indented under it"));

			const UClass* Base = Item.Kind == TEXT("decorator") ? UBTDecorator::StaticClass() : Item.Kind == TEXT("service") ? UBTService::StaticClass() : UBTNode::StaticClass();
			UClass* Class = FindClass(Label, Base, PrefixesOf(Item.Kind));
			if (Class && !bSub && !Class->IsChildOf<UBTTaskNode>() && !Class->IsChildOf<UBTCompositeNode>()) Class = nullptr;
			if (!Id.IsEmpty())
			{
				const FKnown* Found = Known.Find(Id);
				bool bTwice = false;
				if (Found) Used.Add(Found->Node, &bTwice);
				if (!Found) Problems.Add(Item.Line, FString::Printf(TEXT("there is no #%s in this tree. Leave the # out to add a new node"), *Id));
				else if (bTwice) Problems.Add(Item.Line, FString::Printf(TEXT("#%s is used twice. Leave the # out of the copy"), *Id));
				else if (Found->Kind != Item.Kind) Problems.Add(Item.Line, FString::Printf(TEXT("#%s is a %s, not a %s"), *Id, *Found->Kind, *Item.Kind));
				else if (Found->Node->NodeInstance && Found->Node->NodeInstance->GetClass() != Class)
				{
					Problems.Add(Item.Line, FString::Printf(TEXT("#%s is a %s, not a %s. Leave the # out to replace it"), *Id, *ClassLabel(Found->Node->NodeInstance->GetClass(), PrefixesOf(Item.Kind)), *Label));
				}
				else Item.Node = Found->Node;
				if (Item.Node && !Item.Node->NodeInstance && Item.Props.IsValid() && Item.Props->Values.Num()) Problems.Add(Item.Line, TEXT("values cannot be set on this one"));
				continue;
			}
			if (!Class || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				Problems.Add(Item.Line, FString::Printf(TEXT("'%s' is not a %s that can be placed. behavior_tree_nodes lists the names; a Blueprint one is given by its asset path"),
					*Label, bSub ? *Item.Kind : TEXT("task or composite")));
				continue;
			}
			const TCHAR* Suffix = Item.Kind == TEXT("decorator") ? TEXT("Decorator") : Item.Kind == TEXT("service") ? TEXT("Service")
				: Class->IsChildOf<UBTComposite_SimpleParallel>() ? TEXT("SimpleParallel") : Class->IsChildOf<UBTCompositeNode>() ? TEXT("Composite")
				: Class->IsChildOf<UBTTask_RunBehavior>() ? TEXT("SubtreeTask") : TEXT("Task");
			Item.Node = NewObject<UBehaviorTreeGraphNode>(Graph, GraphNodeClass(Suffix), NAME_None, RF_Transactional);
			UAIGraphNode::UpdateNodeClassDataFrom(Class, Item.Node->ClassData);
			if (!bSub) Graph->AddNode(Item.Node, /*bUserAction=*/false, /*bSelectNewNode=*/false);
			Item.Node->CreateNewGuid();
			Item.Node->PostPlacedNewNode();
			Item.Node->AllocateDefaultPins();
			if (!Item.Node->NodeInstance) Problems.Add(Item.Line, FString::Printf(TEXT("'%s' could not be created"), *Label));
			++Created;
		}
		if (Problems.Any()) return;

		// 2. Put them together: decorators and services in their lists, children on the pins.
		bool bSameShape = Created == 0;
		TArray<TArray<UBehaviorTreeGraphNode*>> OldChildren;
		for (FItem& Item : Items) OldChildren.Add(ChildrenOf(Item.Node));
		bSameShape &= ChildrenOf(Root).Num() == 1 && ChildrenOf(Root)[0] == Items[0].Node;
		for (FItem& Item : Items)
		{
			Item.Node->Decorators.RemoveAll([](const UBehaviorTreeGraphNode* Sub) { return !Sub || !Sub->bInjectedNode; });
			Item.Node->Services.Reset();
			Item.Node->SubNodes.Reset();
			if (Item.Kind == TEXT("node")) Item.Node->BreakAllNodeLinks();
		}
		Root->BreakAllNodeLinks();
		for (int32 i = 0; i < Items.Num(); ++i)
		{
			FItem& Item = Items[i];
			if (Item.Kind == TEXT("node"))
			{
				if (i > 0) Items[Item.Parent].Children.Add(i);
				continue;
			}
			UBehaviorTreeGraphNode* Owner = Items[Item.Parent].Node;
			Item.Node->ParentNode = Owner;
			if (Item.Kind == TEXT("service")) Owner->Services.Add(Item.Node);
			else
			{
				const int32 Injected = Owner->Decorators.IndexOfByPredicate([](const UBehaviorTreeGraphNode* Sub) { return Sub->bInjectedNode; });
				Owner->Decorators.Insert(Item.Node, Injected == INDEX_NONE ? Owner->Decorators.Num() : Injected);
			}
		}
		const UEdGraphSchema* Schema = Graph->GetSchema();
		auto Connect = [&](UEdGraphPin* Out, FItem& To)
		{
			UEdGraphPin* In = PinsOf(To.Node, EGPD_Input)[0];
			const FPinConnectionResponse Response = Schema->CanCreateConnection(Out, In);
			if (Response.Response == CONNECT_RESPONSE_DISALLOW) Problems.Add(To.Line, Response.Message.ToString());
			else Out->MakeLinkTo(In);
		};
		Connect(PinsOf(Root, EGPD_Output)[0], Items[0]);
		for (int32 i = 0; i < Items.Num(); ++i)
		{
			FItem& Item = Items[i];
			for (UBehaviorTreeGraphNode* Sub : Item.Node->Decorators) Item.Node->SubNodes.Add(Sub);
			for (UBehaviorTreeGraphNode* Sub : Item.Node->Services) Item.Node->SubNodes.Add(Sub);
			TArray<UBehaviorTreeGraphNode*> Children;
			for (const int32 Child : Item.Children) Children.Add(Items[Child].Node);
			bSameShape &= Children == OldChildren[i];
			const TArray<UEdGraphPin*> Outputs = PinsOf(Item.Node, EGPD_Output);
			if (Outputs.Num() == 0 && Children.Num()) Problems.Add(Items[Item.Children[0]].Line, TEXT("a task cannot have other nodes under it, only decorators and services"));
			else if (Outputs.Num() > 1 && Children.Num() != Outputs.Num()) Problems.Add(Item.Line, TEXT("this needs exactly two children: the main task, then what runs beside it"));
			else for (int32 c = 0; c < Item.Children.Num(); ++c) Connect(Outputs[Outputs.Num() > 1 ? c : 0], Items[Item.Children[c]]);
		}

		// 3. Take out what the text left out. Nodes that were never connected to the root are somebody's scratch work: kept.
		for (const auto& Pair : Known)
		{
			if (Used.Contains(Pair.Value.Node) || !Before.Contains(Pair.Value.Owner)) continue;
			Removed.Add(Pair.Key);
			if (Pair.Value.Kind != TEXT("node")) continue;
			Pair.Value.Node->BreakAllNodeLinks();
			Graph->RemoveNode(Pair.Value.Node);
		}

		// 4. Values.
		for (FItem& Item : Items)
		{
			UObject* Instance = Item.Node->NodeInstance;
			if (!Instance) continue;
			FString Why = ImportProps(Instance, Item.Props, /*bReplace=*/true, EScope::Instance);
			if (Why.IsEmpty() && Item.Props.IsValid())
			{
				// CLAUDE-NOTE: some nodes keep a second, hidden copy of a value and refresh it only when told of the change.
				// Doing that may clear the key (Set Key Value tasks), so the values are written once more afterwards.
				for (const auto& Pair : Item.Props->Values)
				{
					FProperty* Prop = Instance->GetClass()->FindPropertyByName(FName(*FString(*Pair.Key)));
					const FStructProperty* Struct = CastField<FStructProperty>(Prop);
					if (!Prop || (Struct && Struct->Struct == FBlackboardKeySelector::StaticStruct())) continue;
					FPropertyChangedEvent Event(Prop);
					Instance->PostEditChangeProperty(Event);
				}
				Why = ImportProps(Instance, Item.Props, /*bReplace=*/true, EScope::Instance);
			}
			if (!Why.IsEmpty()) Problems.Add(Item.Line, Why);
		}
		if (Problems.Any()) return;
		if (!bSameShape) // otherwise the layout somebody made stays as it is
		{
			double NextX = 0;
			Arrange(Items, 0, 130, NextX);
			Root->NodePosX = Items[0].Node->NodePosX;
			Root->NodePosY = 0;
		}

		// 5. Rebuild the tree that runs, then have every node look at its key again now that the key is resolved.
		Graph->UnlockUpdates();
		Graph->UpdateInjectedNodes();
		Graph->UpdateAsset();
		FProperty* KeyType = FBlackboardKeySelector::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FBlackboardKeySelector, SelectedKeyType));
		for (FItem& Item : Items)
		{
			UObject* Instance = Item.Node->NodeInstance;
			if (!Instance) continue;
			for (TFieldIterator<FStructProperty> It(Instance->GetClass()); It; ++It)
			{
				if (It->Struct != FBlackboardKeySelector::StaticStruct()) continue;
				FPropertyChangedEvent Event(KeyType);
				Instance->PostEditChangeProperty(Event);
				const FBlackboardKeySelector* Selector = It->ContainerPtrToValuePtr<FBlackboardKeySelector>(Instance);
				const FBlackboard::FKey Id = Tree->BlackboardAsset ? Tree->BlackboardAsset->GetKeyID(Selector->SelectedKeyName) : FBlackboard::InvalidKey;
				const FBlackboardEntry* Entry = Id == FBlackboard::InvalidKey ? nullptr : Tree->BlackboardAsset->GetKey(Id);
				if (!Entry || !Entry->KeyType || Selector->AllowedTypes.Num() == 0) continue;
				const bool bFits = Selector->AllowedTypes.ContainsByPredicate([Entry](UBlackboardKeyType* Allowed) { return Allowed && Entry->KeyType->IsAllowedByFilter(Allowed); });
				if (!bFits)
				{
					Problems.Add(Item.Line, FString::Printf(TEXT("%s: the key '%s' is of type %s, which this node cannot use"), *It->GetName(),
						*Entry->EntryName.ToString(), *Entry->KeyType->GetClass()->GetName().Replace(TEXT("BlackboardKeyType_"), TEXT(""))));
				}
			}
			for (const FString& Missing : MissingKeys(Instance, Tree->BlackboardAsset)) Problems.Add(Item.Line, Missing);
			if (!Item.Node->ErrorMessage.IsEmpty()) Problems.Add(Item.Line, Item.Node->ErrorMessage);
		}
		Graph->NotifyGraphChanged();
	}
}

// ============================================================
// Handlers
// ============================================================

FString FBlueprintMCPServer::HandleGetBehaviorTree(const TMap<FString, FString>& Params)
{
	using namespace BPMCPBehaviorTree;
	const FString Path = Params.FindRef(TEXT("path"));
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	UBehaviorTree* Tree = Load<UBehaviorTree>(Path);
	if (!Tree) return MakeErrorJson(FString::Printf(TEXT("There is no Behavior Tree at '%s'"), *Path));
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("path"), Tree->GetOutermost()->GetName());
	Describe(Tree, Result);
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleApplyBehaviorTree(const FString& Body)
{
	using namespace BPMCPBehaviorTree;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, BlackboardPath;
	bool bDryRun = false;
	const FJsonValues* Lines = nullptr;
	Json->TryGetStringField(TEXT("path"), Path);
	Json->TryGetBoolField(TEXT("dryRun"), bDryRun);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	if (!Json->TryGetArrayField(TEXT("nodes"), Lines) || Lines->Num() == 0) return MakeErrorJson(TEXT("Nothing to write: the text has no nodes"));
	for (const TSharedPtr<FJsonValue>& Line : *Lines) if (Line->Type != EJson::Object) return MakeErrorJson(TEXT("Every entry of 'nodes' has to be an object"));
	if (GEditor && GEditor->PlayWorld) return MakeErrorJson(TEXT("Play-in-editor is running. Stop it first"));
	const bool bSetBlackboard = Json->TryGetStringField(TEXT("blackboard"), BlackboardPath);
	UBlackboardData* Blackboard = Load<UBlackboardData>(BlackboardPath);
	if (!BlackboardPath.IsEmpty() && !Blackboard) return MakeErrorJson(FString::Printf(TEXT("There is no Blackboard at '%s'. Make it with the blackboard tool"), *BlackboardPath));
	UBehaviorTree* Tree = Load<UBehaviorTree>(Path);
	const bool bNew = !Tree;
	if (bNew)
	{
		const FString Error = WhyNotNew(Path);
		if (!Error.IsEmpty()) return MakeErrorJson(Error);
		Tree = NewObject<UBehaviorTree>(CreatePackage(*Path), *FPackageName::GetShortName(Path), RF_Public | RF_Standalone | RF_Transactional);
	}

	FProblems Problems;
	int32 Created = 0;
	TArray<FString> Removed;
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	GraphOf(Tree);
	UBehaviorTree* Copy = nullptr;
	{
		TGuardValue<ITransaction*> NoUndo(GUndo, nullptr); // trying it out is not part of anyone's undo history
		Copy = CastChecked<UBehaviorTree>(StaticDuplicateObject(Tree, GetTransientPackage()));
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Write(Copy, *Lines, bSetBlackboard, Blackboard, Problems, Created, Removed);
	}
	const bool bOk = !Problems.Any();
	bool bSaved = false;
	if (bOk && !bDryRun)
	{
		{
			const FScopedTransaction Transaction(FText::FromString(TEXT("Write behavior tree")));
			Created = 0;
			Removed.Reset();
			Write(Tree, *Lines, bSetBlackboard, Blackboard, Problems, Created, Removed);
		}
		if (bNew) FAssetRegistryModule::AssetCreated(Tree);
		Tree->MarkPackageDirty();
		bSaved = SaveGenericPackage(Tree);
		Describe(Tree, Result);
	}
	else
	{
		if (bOk) Describe(Copy, Result);
		if (bNew) Discard(Tree);
	}
	Copy->MarkAsGarbage();
	UE_LOG(LogTemp, Display, TEXT("BlueprintMCP: write behavior tree '%s'%s: %d problems"), *Path, bDryRun ? TEXT(" (dry run)") : TEXT(""), Problems.Items.Num());
	Result->SetStringField(TEXT("path"), Path);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (bDryRun || bSaved));
	Result->SetBoolField(TEXT("dryRun"), bDryRun);
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	Result->SetNumberField(TEXT("created"), Created);
	Result->SetArrayField(TEXT("removed"), Strings(Removed));
	return JsonToString(Result);
}

FString FBlueprintMCPServer::HandleListBehaviorTreeNodes(const TMap<FString, FString>& Params)
{
	using namespace BPMCPBehaviorTree;
	const FString Filter = Params.FindRef(TEXT("filter"));
	// Blueprint nodes are only known to the asset registry until somebody uses them.
	TSet<FTopLevelAssetPath> Derived;
	FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetDerivedClassNames({ UBTNode::StaticClass()->GetClassPathName() }, {}, Derived);
	for (const FTopLevelAssetPath& Class : Derived)
	{
		if (!Class.GetPackageName().ToString().StartsWith(TEXT("/Script/"))) LoadObject<UClass>(nullptr, *Class.ToString(), nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	TArray<UClass*> Classes;
	GetDerivedClasses(UBTNode::StaticClass(), Classes);
	Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });
	FJsonValues Out;
	for (const UClass* Class : Classes)
	{
		const TCHAR* Kind = Class->IsChildOf<UBTDecorator>() ? TEXT("decorator") : Class->IsChildOf<UBTService>() ? TEXT("service")
			: Class->IsChildOf<UBTCompositeNode>() ? TEXT("composite") : Class->IsChildOf<UBTTaskNode>() ? TEXT("task") : nullptr;
		if (!Kind || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_Hidden)) continue;
		if (Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_"))) continue;
		const FString Label = ClassLabel(Class, PrefixesOf(Kind));
		if (!Filter.IsEmpty() && !Label.Contains(Filter) && Filter != Kind) continue;
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("class"), Label);
		Item->SetStringField(TEXT("kind"), Kind);
		Item->SetStringField(TEXT("properties"), ListProps(Class, EScope::Instance));
		Out.Add(MakeShared<FJsonValueObject>(Item));
	}
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetArrayField(TEXT("nodes"), Out);
	return JsonToString(Result);
}

// ============================================================
// Blackboards
// ============================================================

namespace BPMCPBehaviorTree
{
	TSharedRef<FJsonObject> DescribeKey(const FBlackboardEntry& Key, bool bInherited)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("name"), Key.EntryName.ToString());
		Out->SetStringField(TEXT("type"), Key.KeyType ? Key.KeyType->GetClass()->GetName().Replace(TEXT("BlackboardKeyType_"), TEXT("")) : TEXT("(missing)"));
		Out->SetBoolField(TEXT("inherited"), bInherited);
		if (Key.bInstanceSynced) Out->SetBoolField(TEXT("instanceSynced"), true);
		if (!Key.EntryDescription.IsEmpty()) Out->SetStringField(TEXT("description"), Key.EntryDescription);
		if (!Key.EntryCategory.IsNone()) Out->SetStringField(TEXT("category"), Key.EntryCategory.ToString());
		if (Key.KeyType) Out->SetObjectField(TEXT("settings"), ExportProps(Key.KeyType));
		return Out;
	}

	/** Object/Class keys: the class they hold. Enum keys: the enum. Returns what went wrong. */
	FString SetBase(UBlackboardKeyType* KeyType, const FString& Base)
	{
		const UClass* TypeClass = KeyType->GetClass();
		if (FObjectPropertyBase* BaseClass = FindFProperty<FObjectPropertyBase>(TypeClass, TEXT("BaseClass")))
		{
			UClass* Of = FindClass(Base, UObject::StaticClass());
			if (!Of) return FString::Printf(TEXT("there is no class '%s'"), *Base);
			BaseClass->SetObjectPropertyValue_InContainer(KeyType, Of);
			return FString();
		}
		if (FObjectPropertyBase* EnumType = FindFProperty<FObjectPropertyBase>(TypeClass, TEXT("EnumType")))
		{
			UEnum* Of = Base.Contains(TEXT("/")) ? Load<UEnum>(Base) : FindFirstObject<UEnum>(*Base, EFindFirstObjectOptions::NativeFirst);
			if (!Of) return FString::Printf(TEXT("there is no enum '%s'. Give a C++ name (ECollisionChannel) or an asset path"), *Base);
			EnumType->SetObjectPropertyValue_InContainer(KeyType, Of);
			// CLAUDE-NOTE: a C++ enum is stored by name (EnumName wins over EnumType, and the key type resolves and
			// validates it in its own property-changed handler); an enum asset only by reference.
			if (FStrProperty* EnumName = FindFProperty<FStrProperty>(TypeClass, TEXT("EnumName")))
			{
				EnumName->SetPropertyValue_InContainer(KeyType, Of->IsNative() ? Of->GetName() : FString());
				FPropertyChangedEvent Event(EnumName);
				KeyType->PostEditChangeProperty(Event);
			}
			return FString();
		}
		return TEXT("only Object, Class and Enum keys have a base");
	}
}

FString FBlueprintMCPServer::HandleBlackboard(const FString& Body)
{
	using namespace BPMCPBehaviorTree;
	const TSharedPtr<FJsonObject> Json = ParseBodyJson(Body);
	if (!Json.IsValid()) return MakeErrorJson(TEXT("Invalid JSON body"));
	FString Path, ParentPath;
	Json->TryGetStringField(TEXT("path"), Path);
	if (Path.IsEmpty()) return MakeErrorJson(TEXT("Missing required field: path"));
	const FJsonValues Empty;
	const FJsonValues* Keys = &Empty;
	const FJsonValues* Remove = &Empty;
	Json->TryGetArrayField(TEXT("keys"), Keys);
	Json->TryGetArrayField(TEXT("remove"), Remove);
	const bool bSetParent = Json->TryGetStringField(TEXT("parent"), ParentPath);
	const bool bWrite = Keys->Num() || Remove->Num() || bSetParent;
	if (bWrite && GEditor && GEditor->PlayWorld) return MakeErrorJson(TEXT("Play-in-editor is running. Stop it first"));
	UBlackboardData* Board = Load<UBlackboardData>(Path);
	const bool bNew = !Board;
	if (bNew)
	{
		if (!bWrite) return MakeErrorJson(FString::Printf(TEXT("There is no Blackboard at '%s'"), *Path));
		const FString Error = WhyNotNew(Path);
		if (!Error.IsEmpty()) return MakeErrorJson(Error);
		Board = NewObject<UBlackboardData>(CreatePackage(*Path), *FPackageName::GetShortName(Path), RF_Public | RF_Standalone | RF_Transactional);
	}

	FProblems Problems;
	TArray<FString> Users;
	bool bSaved = false;
	if (bWrite)
	{
		// Everything is prepared in a list of its own; the asset only gets it when there is nothing wrong with it.
		TArray<FBlackboardEntry> Entries = Board->Keys;
		UBlackboardData* Parent = Board->Parent;
		if (bSetParent)
		{
			Parent = Load<UBlackboardData>(ParentPath);
			if (!ParentPath.IsEmpty() && !Parent) Problems.Add(0, FString::Printf(TEXT("there is no Blackboard at '%s'"), *ParentPath));
			else if (Parent && (Parent == Board || Parent->IsChildOf(*Board))) Problems.Add(0, TEXT("a blackboard cannot be its own parent"));
		}
		for (const TSharedPtr<FJsonValue>& Name : *Remove)
		{
			const FName Key(*Name->AsString());
			if (Entries.RemoveAll([Key](const FBlackboardEntry& E) { return E.EntryName == Key; }) == 0) Problems.Add(0, FString::Printf(TEXT("remove: it has no key '%s' of its own"), *Key.ToString()));
		}
		for (const TSharedPtr<FJsonValue>& Value : *Keys)
		{
			const TSharedPtr<FJsonObject>* SpecPtr = nullptr;
			FString Name, Type, Base, Category;
			bool bSynced = false;
			if (Value->TryGetObject(SpecPtr)) (*SpecPtr)->TryGetStringField(TEXT("name"), Name);
			if (Name.IsEmpty())
			{
				Problems.Add(0, TEXT("every key needs a name"));
				continue;
			}
			const FJsonObject& Spec = **SpecPtr;
			if (Parent && Parent->GetKeyID(FName(*Name)) != FBlackboard::InvalidKey)
			{
				Problems.Add(0, FString::Printf(TEXT("%s: the parent blackboard already has this key"), *Name));
				continue;
			}
			FBlackboardEntry* Entry = Entries.FindByPredicate([&Name](const FBlackboardEntry& E) { return E.EntryName == FName(*Name); });
			Spec.TryGetStringField(TEXT("type"), Type);
			UClass* Class = nullptr;
			if (!Type.IsEmpty())
			{
				const TCHAR* Prefix[] = { TEXT("BlackboardKeyType_") };
				Class = FindClass(Type, UBlackboardKeyType::StaticClass(), Prefix);
				if (Class && Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated)) Class = nullptr;
			}
			if (!Class && (!Entry || !Type.IsEmpty()))
			{
				Problems.Add(0, Type.IsEmpty() ? FString::Printf(TEXT("%s: a new key needs a type"), *Name)
					: FString::Printf(TEXT("%s: '%s' is not a key type. Use Bool, Int, Float, String, Name, Vector, Rotator, Enum, Object or Class"), *Name, *Type));
				continue;
			}
			if (!Entry)
			{
				Entry = &Entries.AddDefaulted_GetRef();
				Entry->EntryName = FName(*Name);
			}
			// Never the key object that is in use: a problem further down must leave the asset as it was.
			Entry->KeyType = Entry->KeyType && (!Class || Entry->KeyType->GetClass() == Class) ? DuplicateObject<UBlackboardKeyType>(Entry->KeyType, Board)
				: NewObject<UBlackboardKeyType>(Board, Class, NAME_None, RF_Transactional);
			Spec.TryGetStringField(TEXT("description"), Entry->EntryDescription);
			if (Spec.TryGetStringField(TEXT("category"), Category)) Entry->EntryCategory = FName(*Category);
			if (Spec.TryGetBoolField(TEXT("instanceSynced"), bSynced)) Entry->bInstanceSynced = bSynced;
			FString Why;
			if (Spec.TryGetStringField(TEXT("base"), Base)) Why = SetBase(Entry->KeyType, Base);
			const TSharedPtr<FJsonObject>* Settings = nullptr;
			if (Why.IsEmpty() && Spec.TryGetObjectField(TEXT("settings"), Settings)) Why = ImportProps(Entry->KeyType, *Settings, /*bReplace=*/false);
			if (!Why.IsEmpty()) Problems.Add(0, FString::Printf(TEXT("%s: %s"), *Name, *Why));
		}
		if (!Problems.Any())
		{
			{
				const FScopedTransaction Transaction(FText::FromString(TEXT("Edit blackboard")));
				Board->Modify();
				Board->Parent = Parent;
				Board->Keys = MoveTemp(Entries);
				for (const TCHAR* Name : { TEXT("Parent"), TEXT("Keys") })
				{
					FPropertyChangedEvent Event(UBlackboardData::StaticClass()->FindPropertyByName(Name));
					Board->PostEditChangeProperty(Event);
				}
			}
			if (bNew) FAssetRegistryModule::AssetCreated(Board);
			Board->MarkPackageDirty();
			bSaved = SaveGenericPackage(Board);
			TArray<FName> Referencers;
			FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetReferencers(Board->GetPackage()->GetFName(), Referencers);
			for (const FName& User : Referencers) Users.Add(User.ToString());
		}
		else if (bNew)
		{
			Discard(Board);
			Board = nullptr;
		}
	}

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	FJsonValues Rows;
	if (Board)
	{
		for (const FBlackboardEntry& Key : Board->ParentKeys) Rows.Add(MakeShared<FJsonValueObject>(DescribeKey(Key, true)));
		for (const FBlackboardEntry& Key : Board->Keys) Rows.Add(MakeShared<FJsonValueObject>(DescribeKey(Key, false)));
		Result->SetStringField(TEXT("parent"), Board->Parent ? Board->Parent->GetOutermost()->GetName() : FString());
	}
	Result->SetStringField(TEXT("path"), Path);
	Result->SetBoolField(TEXT("success"), !Problems.Any() && (!bWrite || bSaved));
	Result->SetBoolField(TEXT("written"), bWrite && !Problems.Any());
	Result->SetBoolField(TEXT("saved"), bSaved);
	Result->SetArrayField(TEXT("keys"), Rows);
	Result->SetArrayField(TEXT("usedBy"), Strings(Users));
	Result->SetArrayField(TEXT("problems"), Problems.Items);
	return JsonToString(Result);
}
