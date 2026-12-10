# Unreal Engine 5.7 features, and whether BlueprintMCP can drive them

Compiled 2026-12-10. Nothing here was run in an editor. "Reachable" means the class or function was found in the
UE 5.8.4 source and is exposed to script. UE 5.7 itself is not installed here.

## Sources and how to read this

- **[N57]** Official 5.7 release notes, read in a browser:
  https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-5-7-release-notes?application_version=5.7
  "What's New" was read in full. The long detailed list was read only for the areas that matter here.
- **[N58]** Official 5.8 release notes, only searched for the status of 5.7 features:
  https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-5-8-release-notes?application_version=5.8
- **[F57]** Epic's release post: https://forums.unrealengine.com/t/unreal-engine-5-7-released/2673913
  (read because the announcement blog on unrealengine.com refused the fetch with HTTP 403; the blog was NOT read).
- **[L]** Local files. Paths are relative to `<UE install>\UE_5.8\Engine\`, compared with `UE_5.6`.

5.7 status comes from [N57]. 5.8 status comes from [N58] where marked, otherwise from `.uplugin` flags or source labels.
"No label" means no status label was found. "Off" means the plugin must be enabled in the project, then the editor restarted.
"New since 5.6" means absent from 5.6 and present in 5.8.4. Only [N57] ties a feature to 5.7; single functions may be 5.8 additions.

Coverage types (one per feature, the best route):
**DEDICATED** our own tool · **PYTHON** through `run_python` · **EPIC-MCP** through `epic_call` (5.8 only; Epic's server
and the toolset plugin must be on) · **CVAR/PROPERTY** a console variable or setting · **UI-ONLY/C++-ONLY** · **UNKNOWN**

Python names are the snake_case form of the C++ names (`UFooBar::DoThing` is `unreal.FooBar.do_thing`).

---

## Rendering and lighting

### 1. MegaLights
Many shadowed dynamic lights at a near-fixed cost. 5.7 adds directional lights, Niagara lights, translucency and hair, with less noise.
- Status: 5.7 Beta; 5.8 Production Ready [N58].
- Enable: `r.MegaLights.EnableForProject` (default 0). Also per Post Process Volume (`bMegaLights`) and per light (`bAllowMegaLights`, `MegaLightsShadowMethod`).
- **Coverage: DEDICATED** `set_renderer_mode` (megaLights), read with `get_renderer_state`. Tune with `set_cvar`.
- Source: [N57]; [L] `Source/Runtime/Renderer/Private/MegaLights/MegaLights.cpp`, `Source/Runtime/Engine/Classes/Engine/RendererSettings.h`
- Gotcha: `r.MegaLights.DownsampleFactor` (5.6) gave way to `r.MegaLights.DownsampleMode`, so re-check 5.6 tuning. Needs ray tracing support. The tool sets a cvar; put it in DefaultEngine.ini to keep it.

### 2. Substrate materials
The layered material system that replaces fixed shading models.
- Status: 5.7 Production Ready; 5.8 no beta label (5.6 said Beta).
- Enable: project setting `r.Substrate` (`RendererSettings.bEnableSubstrate`), restart needed. Format: `r.Substrate.ProjectGBufferFormat` (0 = Blendable, 1 = Adaptive).
- **Coverage: DEDICATED** `add_material_expression`, `connect_material_pins`, `get_material_graph` (Substrate nodes are ordinary expressions).
- Source: [N57]; [L] `Source/Runtime/RenderCore/Private/RenderUtils.cpp`, `Source/Editor/GameProjectGeneration/Private/GameProjectUtils.cpp`
- Gotcha: "on by default" means NEW projects: the project wizard writes the setting, while the cvar default is still 0. A 5.6 project without the setting should therefore stay off after upgrade (read from code, not tested). Blendable allows one closure per pixel; layered looks need Adaptive.

### 3. Nanite Foliage (assemblies, skinning, voxels)
Very dense trees and plants without LOD popping, built from instanced parts.
- Status: 5.7 Experimental; 5.8 still labelled Experimental in Project Settings.
- Enable: `r.Nanite.Foliage` (default 0, read-only: set in ini, restart). `r.Nanite.AllowAssemblies` enables only assemblies. Plugin `NaniteAssemblyEditorUtils`: off, experimental, new since 5.6.
- Classes: `UNaniteAssemblyStaticMeshBuilder` (BeginNewStaticMeshAssemblyBuild, AddAssemblyPart(s), AddAssemblyPartsFromComponent, FinishAssemblyBuild), `UNaniteAssemblySkeletalMeshBuilder`.
- **Coverage: PYTHON**
- Source: [N57]; [L] `Source/Runtime/Engine/Private/Rendering/NaniteResources.cpp`, `Plugins/Experimental/NaniteAssemblyEditorUtils/`
- Gotcha: `set_cvar` at runtime cannot turn it on.

### 4. Dynamic Wind
Procedural wind that bends skinned Nanite foliage.
- Status: 5.7 Experimental; 5.8 plugin `DynamicWind`: off, experimental, new since 5.6.
- Classes: `UDynamicWindSubsystem` (UpdateWindParameters, GetBlendedWindAmplitude), `FDynamicWindParameters`, `UDynamicWindBlueprintLibrary` (ConvertPivotPainterTreeToSkeletalMesh, ImportDynamicWindSkeletalDataFromFile).
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/Experimental/DynamicWind/`
- Gotcha: it works from skeletal wind data, so static-mesh trees need converting first.

### 5. Heterogeneous Volumes
Lit, shadowed smoke and fire volumes; 5.7 improves directional-light shadows.
- Status: 5.7 Beta (the 5.6 notes had said production-ready); 5.8 label not found.
- Enable: `r.HeterogeneousVolumes` (default 1), shadows `r.HeterogeneousVolumes.Shadows` (default 0). Class `UHeterogeneousVolumeComponent`.
- **Coverage: CVAR/PROPERTY** `set_cvar`, `set_actor_property`
- Source: [N57]; [L] `Source/Runtime/Renderer/Private/HeterogeneousVolumes/`
- Gotcha: the shadow cvar needed a restart in 5.6, not in 5.8. Low scalability levels disallow the feature.

### 6. SMAA anti-aliasing
Edge smoothing without temporal ghosting. Worth a look for LED walls.
- Status: 5.7 Experimental; 5.8 label not found.
- Enable: `r.AntiAliasingMethod 5` (default 4, TSR), quality `r.SMAA.Quality`. New since 5.6 (`AAM_SMAA`).
- **Coverage: CVAR/PROPERTY** `set_cvar`
- Source: [N57]; [L] `Source/Runtime/Engine/Public/SceneUtils.h`
- Gotcha: no temporal smoothing, so Lumen and MegaLights noise may show more (expectation, not tested).

### 7. Changed Lumen and shadow defaults
Same scene, possibly a different picture or cost after upgrading.
- Status: no label.
- What: tracing of mesh distance fields off and being retired (`r.Lumen.TraceMeshSDFs`); half-resolution integration at High; receiver masks for directional virtual shadow maps on.
- **Coverage: CVAR/PROPERTY** `set_cvar`, `get_renderer_state`
- Source: [N57]
- Gotcha: compare renders before and after an upgrade. `r.Lumen.ScreenProbeGather.MaxRayIntensity` is listed in the 5.7 notes, but its source default is 10 in both 5.6.1 and 5.8.4, so it is not a 5.6 to 5.8 change. It can still dim bounce light from small, very bright emissives.

### 8. Material Parameter Collection inheritance and named scalar options
A collection can derive from a base collection, and scalar parameters can show named choices.
- Status: no label.
- Classes, new since 5.6: `UMaterialParameterCollection.GetBaseParameterCollection`; `UMaterialExpressionScalarParameter.Enumeration`, `EnumerationIndex`.
- **Coverage: PYTHON** for reading the base and setting the choices. A scripted way to set the base was not found.
- Source: [N57]; [L] `Source/Runtime/Engine/Public/Materials/MaterialParameterCollection.h`

## Animation and Sequencer

### 9. New IK Retargeter operations
Floor contact, crotch height, chain stretch and bone filtering for cleaner retargets between body shapes.
- Status: 5.7 no label; 5.8 production plugin `IKRig`, on.
- Classes: `UIKRetargeterController` (AddRetargetOp, GetOpController, RunOpInitialSetup); new since 5.6: `UIKRetargetFloorConstraintController`, `UIKRetargetStretchChainController`, `UIKRetargetFilterBoneController`; pelvis settings SourceCrotchOffset, TargetCrotchOffset, FloorConstraintWeight.
- **Coverage: PYTHON** Our `retarget_setup`, `retarget_align_pose` and `retarget_animations` use only the default operations.
- Source: [N57]; [L] `Plugins/Animation/IKRig/Source/`
- Gotcha: 5.8 adds foot definitions on top [N58].

### 10. Stretch Limb solver and faster full-body IK
A light arm/leg solver that can stretch.
- Status: no label. Plugin `IKRig`, on.
- Classes: `FIKRigStretchLimbSolver`, added through `UIKRigController.AddSolver`.
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/Animation/IKRig/Source/IKRig/`

### 11. Spatially aware retargeting
Keeps contact between body parts, so hands do not sink into a bigger character.
- Status: 5.7 Experimental; 5.8 plugin `RelativeIKOp`: off, experimental, new since 5.6.
- Classes: `UIKRetargetBodyIntersectController`, `UIKRetargetRelativeIKController`.
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/Experimental/Animation/RelativeIKOp/`

### 12. Sequence Validator
Checks a sequence for common faults.
- Status: 5.7 Experimental; 5.8 plugin `SequenceValidator`: on, experimental, new since 5.6.
- **Coverage: DEDICATED** our own `validate_sequence` does this job, on 5.6 too. Epic's panel has no script functions.
- Source: [N57]; [L] `Plugins/MovieScene/SequenceValidator/`
- Gotcha: the two use different rules; a pass in one is not a pass in the other.

### 13. Ease Curve Tool
Visual ease presets for keys.
- Status: 5.7 Beta; 5.8 plugin `EaseCurveTool`: on, beta, new since 5.6.
- **Coverage: UI-ONLY/C++-ONLY** Only preset data (`UEaseCurveLibrary`) is exposed. Use our `seq_curve` instead.
- Source: [N57]; [L] plugin `EaseCurveTool`

### 14. Scripted solo, mute, deactivate, lock and pin of tracks
- Status: no label. Plugin `LevelSequenceEditor`, on.
- Classes: `ULevelSequenceEditorSubsystem.GetScriptingLayer`, then `GetOutliner`, which has Get/Set of MuteNodes, SoloNodes, DeactivatedNodes, LockedNodes and PinnedNodes (new since 5.6).
- **Coverage: DEDICATED** `seq_tracks` for mute and lock. Solo, deactivate and pin need Python or Epic's `SequencerOutlinerTools`.
- Source: [N57]; [L] `Source/Editor/SequencerCore/Public/Scripting/OutlinerScriptingObject.h`
- Gotcha: the Python route works on the sequence that is open in Sequencer.

### 15. Animator Selection Sets
Saved groups of rig controls, with mirroring and file export.
- Status: no label. In `ControlRig` (on). New since 5.6.
- Classes: `UControlRigSequencerEditorLibrary.GetSelectionSets` returns `UAIESelectionSets` (CreateSetItemFromSelection, CreateMirror, SelectItem, KeyAll, ExportAsJsonFile, LoadFromJsonFile).
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/Animation/ControlRig/Source/ControlRigEditor/Public/ControlRigSequencerEditorLibrary.h`

### 16. Control Rig Physics with world collision
Secondary motion in a rig that can collide with the level.
- Status: 5.7 label not recorded; moved to Beta in 5.8 [N58]. Plugin `ControlRigPhysics`: on in 5.8.
- Classes: `FRigUnit_AddPhysicsSolver`; `FRigPhysicsSolverSettings.WorldCollisionType` (default None, new since 5.6).
- **Coverage: EPIC-MCP** `ControlRigTools` (create_node, connect_pins). Our `cr_build` is not known to build physics nodes.
- Source: [N57]; [L] `Plugins/Experimental/ControlRigPhysics/`
- Gotcha: moved out of the `PhysicsControl` plugin, so physics rigs made in 5.6 need `ControlRigPhysics` enabled.

### 17. Blendshape sculpting and Skeletal Editor upgrades
Create and sculpt morph targets, and place bones, inside Unreal.
- Status: 5.7 label not recorded; 5.8 plugin `SkeletalMeshMorphTargetEditingTools`: off, experimental.
- **Coverage: UI-ONLY/C++-ONLY** for sculpting. Scripted alternative: change a copy of the mesh, then Geometry Script `CopyMorphTargetToSkeletalMesh`; bones and weights through `USkeletonModifier` and `USkinWeightModifier` (all in 5.6 already).
- Source: [N57]; [L] `Plugins/Runtime/GeometryScripting/Source/GeometryScriptingCore/Public/GeometryScript/MeshAssetFunctions.h`

### 18. Motion matching inside Choosers
A chooser table can pick by best pose match.
- Status: 5.7 Experimental; 5.8 still marked Experimental in the header. Plugins `PoseSearch` and `Chooser`: off.
- Classes: `FPoseSearchColumn` ("Pose Match"), already in 5.6 source.
- **Coverage: UNKNOWN** A scripted way to add and fill the column was not verified. `pose_search_build` and `pose_search_query` cover databases only.
- Source: [N57]; [L] `Plugins/Animation/PoseSearch/Source/Runtime/Public/PoseSearch/Chooser/PoseSearchChooserColumn.h`

## MetaHuman

### 19. MetaHuman Creator scripting
Create, edit, rig, build and export MetaHumans from Python. The largest scripting gain for this team.
- Status: scripting new in 5.7; plugin `MetaHumanCharacter`: off, beta in both 5.6 and 5.8.
- Classes: `UMetaHumanCharacterEditorSubsystem`: no callable functions in 5.6, about 50 in 5.8 (TryAddObjectToEdit, CommitSkinSettings, RequestAutoRigging, RequestTextureSources, BuildMetaHuman, SpawnMetaHumanActor...). `UMetaHumanCharacterExportBlueprintLibrary` (ExportDCC, DNA, Geometry, Materials).
- **Coverage: PYTHON** Also Epic's `MetaHumanToolset` (plugin `MetaHumanGenerator`) for create, body shape, skin tone and eye colour.
- Source: [N57]; [L] `Plugins/MetaHuman/MetaHumanCharacter/Content/Python/examples/` holds Epic's example scripts; follow their call order.
- Gotcha: open with TryAddObjectToEdit and always close with RemoveObjectToEdit. Auto-rig and texture requests appear to use Epic's cloud; sign-in needs are unverified.

### 20. MetaHuman Live Link from script
Create real-time face capture sources from a camera or microphone.
- Status: no label. Plugin `MetaHumanLiveLink`: off, production.
- Classes, new since 5.6: `UMetaHumanLocalLiveLinkSourceBlueprint` (GetVideoDevices, CreateVideoSource, CreateVideoSubject, CreateAudioSource, CreateAudioSubject).
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/MetaHuman/MetaHumanLiveLink/`

### 21. Hair: joint-based grooms and Dataflow hair setup
Pose hair with bones and set up hair simulation as a graph.
- Status: 5.7 label not recorded; plugin `HairStrands`: off, production.
- **Coverage: EPIC-MCP** plugin `DataflowAgent` (CreateGraph, AddNode, ConnectNodePins). Our groom tools cover bindings only (`rebuild_groom_bindings`, `duplicate_groom_binding`).
- Source: [N57]; [L] plugin `DataflowAgent`
- Gotcha: the hair node names were not found, so this is only the general Dataflow route.

## PCG and world building

### 22. PCG framework
Rule-based scattering and building of scenes.
- Status: 5.7 Production Ready; plugin `PCG` was off and beta in 5.6, on and production in 5.8.
- **Coverage: DEDICATED** `create_pcg_graph`, `add_pcg_node`, `connect_pcg_nodes`, `set_pcg_node_property`, `execute_pcg_graph`, `pcg_*`. Epic's `PCGToolset` adds live node lists and per-node output data.
- Source: [N57]; [L] `Plugins/PCG/`, `Plugins/Experimental/Toolsets/PCGToolset/`
- Gotcha: our `list_pcg_nodes` is a fixed 5.6 list and omits the nodes in 24 to 26.

### 23. PCG Editor Mode
Draw splines, paint points and run graphs as viewport tools.
- Status: no label. Inside the `PCG` plugin.
- **Coverage: UI-ONLY/C++-ONLY** For a similar result, make a spline by script and run a graph on it; Epic's `PCGToolset` has DrawSpline.
- Source: [N57]; [L] `UPCGEditorMode` in `Plugins/PCG/Source/`

### 24. Polygon and spline operators
Offset, clip, combine and split 2D shapes: plots, roads, corridors.
- Status: no label. New since 5.6.
- Classes: `PCGCreatePolygon2DSettings`, `PCGOffsetPolygon2DSettings`, `PCGPolygon2DOperationSettings`, `PCGClipPathsSettings`, `PCGCreateSurfaceFromPolygon2DSettings`, `PCGSplineIntersectionSettings`, `PCGSplitSplinesSettings`.
- **Coverage: DEDICATED** `add_pcg_node` with these class names
- Source: [N57]; [L] `Plugins/PCG/Source/PCG/`

### 25. GPU scene capture and save-texture nodes
Capture the scene in a graph and write the result to a texture asset.
- Status: no label. New since 5.6. Classes: `PCGSceneCaptureSettings`, `PCGSaveTextureToAssetSettings`.
- **Coverage: DEDICATED** `add_pcg_node`
- Source: [N57]; [L] `Plugins/PCG/Source/PCG/`

### 26. Python node in PCG
Run Python inside a graph.
- Status: 5.7 label not recorded; 5.8 plugin `PCGPythonInterop`: off, beta, new since 5.6.
- Classes: `UPCGExecutePythonScriptSettings` (ScriptInputMethod, ScriptSource, ScriptPath).
- **Coverage: DEDICATED** `add_pcg_node` and `set_pcg_node_property`
- Source: [N57]; [L] plugin `PCGPythonInterop`

### 27. Standalone PCG graphs
Graphs that make assets or edit the level without a PCG actor.
- Status: no label. `UPCGGraph.bIsStandaloneGraph`, new since 5.6.
- **Coverage: EPIC-MCP** `PCGToolset` RunPCGInstantGraph, called directly (Epic's comment says not from Python). That "instant" means "standalone" is an inference.
- Source: [N57]; [L] `Plugins/PCG/Source/PCG/Public/Helpers/PCGBlueprintHelpers.h`
- Gotcha: the engine's "Generate Graph Async" is a Blueprint node, hidden from Python. Our `execute_pcg_graph` needs an actor.

### 28. PCG FastGeo interop
Spawns instances without components, for faster runtime generation.
- Status: 5.7 label not recorded; 5.8 plugin `PCGFastGeoInterop`: off, experimental, new since 5.6.
- Enable: the plugin plus `pcg.RuntimeGeneration.ISM.ComponentlessPrimitives 1` (default off).
- **Coverage: CVAR/PROPERTY** `set_cvar`
- Source: [N57]; [L] `Plugins/PCG/Source/PCG/Private/Compute/DataInterfaces/Elements/PCGStaticMeshSpawnerDataInterface.cpp`

### 29. Procedural Vegetation Editor
Grow Nanite-ready trees from a node graph.
- Status: 5.7 Experimental; 5.8 Experimental [N58]. Plugin `ProceduralVegetationEditor`: off, new since 5.6.
- Classes: `UProceduralVegetation`, `UProceduralVegetationGraph` (a `UPCGGraph`), nodes `UPV*Settings` (gravity, carve, scale, foliage, export).
- **Coverage: PYTHON** for editing the graph. A scripted export to a mesh was not verified.
- Source: [N57]; [L] `Plugins/Experimental/ProceduralVegetationEditor/`
- Gotcha: its importer node and preset asset are already deprecated in 5.8.

### 30. Custom HLODs
Supply your own far-distance mesh for a World Partition area.
- Status: no label. Engine class `AWorldPartitionCustomHLOD`, new since 5.6.
- **Coverage: PYTHON** or `spawn_actor`, then set its static mesh
- Source: [N57]; [L] class `AWorldPartitionCustomHLOD`
- Gotcha: only useful in World Partition levels.

## Virtual production and rendering

### 31. New Composure
Rebuilt live compositing: media plates, keying, shadows and reflections through a composite actor.
- Status: reintroduced in 5.7, no label; 5.8 Beta [N58]. Plugin `Composite` (shown as "Composure"): off, new since 5.6. The old one is now "Legacy Composure".
- Classes: `ACompositeActor` (CameraActor, CompositeLayers), layers such as `UCompositeLayerPlate`, shadow/reflection and scene capture; passes for keying, grading, OCIO and distortion.
- **Coverage: PYTHON** Set the properties; their setter functions are hidden from Python.
- Source: [N57]; [L] `Plugins/Compositing/Composite/`
- Gotcha: planar reflection and single-light shadow layers, and passes on every layer, are 5.8 additions [N58].

### 32. Media Profile editor
One place for video inputs, outputs, timecode and genlock.
- Status: no label. 5.8 plugins `MediaProfile` (off, experimental, new) and `MediaFrameworkUtilities` (off, production).
- Classes: `UMediaProfile` (MediaSources, MediaOutputs, TimecodeProvider, CustomTimeStep), `UMediaProfileBlueprintLibrary` (GetMediaProfile, SetMediaProfile).
- **Coverage: PYTHON** Profile contents through `set_editor_property`
- Source: [N57]; [L] plugins `MediaProfile`, `MediaFrameworkUtilities`
- Gotcha: `UMediaProfile` changed plugin between 5.6 and 5.8, so enable `MediaProfile` as well.

### 33. Live Link Broadcast Component
An actor or skeletal mesh can send its motion out as a Live Link subject.
- Status: no label. Plugin `LiveLink`: off, production. New since 5.6.
- Classes: `ULiveLinkBroadcastComponent` (bEnable, SubjectName, Role, SourceMesh, AllowedBoneNames).
- **Coverage: PYTHON** or `add_component` on a Blueprint
- Source: [N57]; [L] `Plugins/Animation/LiveLink/`

### 34. Live Link Hub as capture controller
Run Take Recorder in connected editors from the Hub.
- Status: 5.7 label not recorded; 5.8 plugin `LiveLinkUnrealDevice`: off, experimental, new since 5.6.
- **Coverage: UI-ONLY/C++-ONLY** Our `take_record` covers recording in the local editor.
- Source: [N57]; [L] `Plugins/Animation/LiveLinkUnrealDevice/`
- Gotcha: enable it in both the Hub and the editor.

### 35. Mocap Manager dynamic props
Props that change hands during a capture.
- Status: 5.7 label not recorded; 5.8 Beta [N58]. Plugin `PerformanceCaptureWorkflow`: off.
- Classes: `UPCapPropComponent` (bUseDynamicConstraint, DynamicAttachmentCharacters, DynamicConstraintAttachBones; new since 5.6).
- **Coverage: PYTHON** For keyed previz, use our `prop_attach` and `prop_key`.
- Source: [N57]; [L] `Plugins/VirtualProduction/PerformanceCaptureWorkflow/`

### 36. Take Recorder hitch protection
Protects recorded timing when the editor stutters.
- Status: 5.7 Experimental. Plugin `Takes`: off.
- Enable: `UTakeRecorderProjectSettings.HitchProtectionSettings` (bEnableHitchProtection, CustomTimestep, MaxCatchupSeconds...). 5.8 also exposes it in the Take Recorder Subsystem global settings [N58].
- **Coverage: CVAR/PROPERTY** `take_record` has no option for it
- Source: [N57]; [L] `Plugins/VirtualProduction/Takes/`

### 37. Cinematic Assembly timeline templates
Create shots from a template, or duplicate one with its references replaced.
- Status: plugin `CinematicAssemblyTools`: off, experimental in 5.6 and 5.8.
- Classes: `UCineAssemblyEditorFunctionLibrary` (CreateAssembly, DuplicateAssembly, CreateSchema; new since 5.6, possibly 5.8), `UCineAssemblySchema`.
- **Coverage: PYTHON** Our `seq_master` builds a plain master with shots.
- Source: [N57]; [L] `Plugins/VirtualProduction/CinematicAssemblyTools/`

### 38. Movie Render Graph: material collection modifier, burn-ins, file names
Change material parameters per render layer, and set burn-ins and names per output.
- Status: 5.7 label not recorded; Movie Render Graph is Production Ready in 5.8 [N58]. Plugin `MovieRenderPipeline`: off.
- Classes, new since 5.6: `UMovieGraphMaterialParameterCollectionModifier` and its node; bEnableBurnIn, BurnInClass and BurnInFileNameFormat on the output nodes.
- **Coverage: PYTHON** Our `shot_render_graph` builds only beauty and clean plate.
- Source: [N57]; [L] plugin `MovieRenderPipeline`
- Gotcha: the old separate burn-in node is now hidden. Epic says new features will be graph-only from here on [N58].

### 39. Motion Design toolset
Broadcast graphics: cloners, effectors, Material Designer, rich 3D text, Remote Control.
- Status: 5.7 Production Ready; `Avalanche`, `ClonerEffector`, `DynamicMaterial` and `Text3D` went from beta (5.6) to production (5.8). `Avalanche` and `Text3D` are off.
- Classes: `UText3DComponent` (new GetStyleExtension, GetTokenExtension), `UText3DStyleSet`, `URemoteControlFunctionLibrary` (ExposeProperty, ExposeFunction, ExposeActor).
- **Coverage: PYTHON** for 3D text and Remote Control exposure. Transition Logic, Scene State and Data Link authoring looks UI-only (not verified).
- Source: [N57]; [L] `Plugins/VirtualProduction/Avalanche/`, plugin `Text3D`

## Other

### 40. Subtitles and closed captions
Timed subtitles stored as assets.
- Status: 5.7 label not recorded; 5.8 Beta, promoted from Experimental [N58]. Plugin `SubtitlesAndClosedCaptions`: off.
- Classes: `USubtitlesBlueprintFunctionLibrary` (QueueSubtitlesFromAsset, QueueSubtitle), `USubtitleMigrationUtility.ConvertLegacySubtitles`.
- **Coverage: PYTHON**
- Source: [N57]; [L] plugin `SubtitlesAndClosedCaptions`
- Gotcha: existing subtitles stored as asset user data must be remade.

### 41. Geometry inspection view modes
Clay, Zebra, Front/Back Face and Random Color, for checking meshes.
- Status: no label. `VMI_Clay`, `VMI_Zebra`, `VMI_FrontBackFace`, `VMI_RandomColor`, new since 5.6.
- **Coverage: UNKNOWN** `set_view_mode` does not accept them, and no other scripted route was checked. A small fix in our tool, behind a version gate.
- Source: [N57]; [L] `Source/Runtime/Engine/Classes/Engine/EngineBaseTypes.h`

### 42. Python ticker callbacks and package unlock
Run code later without the Slate tick, and release file locks on loaded assets.
- Status: no label. New since 5.6.
- Functions: `unreal.register_ticker_callback`, `unregister_ticker_callback`; `EditorLoadingAndSavingUtils.FullyLoadPackages`, `FullyLoadAssets`.
- **Coverage: PYTHON**
- Source: [N57]; [L] `Plugins/Experimental/PythonScriptPlugin/Source/PythonScriptPlugin/Private/PyCore.cpp`, `Source/Editor/UnrealEd/Public/FileHelpers.h`
- Note: the unlock may help when a Perforce sync skips files the editor holds (not tested).

### 43. Chaos: destruction reset and scripted cache recording
Reset broken objects, and record simulations from script.
- Status: no label. `ChaosCaching`: off, experimental.
- Functions, new since 5.6: `UGeometryCollectionComponent.ResetState`, `FindLeafTransformByLineTrace`; Cache Manager Start, Stop, IsRecording, FindOrAddObservedComponent.
- **Coverage: PYTHON** Cloth assets: Epic's `ChaosClothAssetToolset`.
- Source: [N57]; [L] plugin `ChaosCaching`

### 44. In-editor AI Assistant
Epic's help chat panel.
- Status: 5.7 Experimental; 5.8 plugin `AIAssistant`: off, experimental, new since 5.6.
- **Coverage: UI-ONLY/C++-ONLY**
- Source: [N57]; [L] plugin `AIAssistant`
- Note: separate from Epic's MCP server, which appears as a 5.8 feature [N58].

## Minor features, not counted

- UI only: Home Screen, Control Rig Dependency View, Constraints window, Audio Insights (Beta in 5.7, Production Ready in 5.8 [N58]), Waveform Editor markers, Media Viewer, User Asset Tags, Mass debugger.
- C++ only: PCG custom data types, channel-agnostic audio types, Iris replication (Beta in 5.7, Production Ready in 5.8 [N58]).
- StateTree improvements: Epic's `StateTreeToolset`.
- MetaSound node configuration (Experimental in 5.8 [N58]): `metasound_build` is not known to set it.
- Geometry Script additions (selection, simplification, tangents): Python; new function names not checked.
- Live Link pause (`PauseSubject`) and `ALiveLinkDataPreview`: in the 5.7 notes but already in the 5.6 source.
- Naming Tokens text widget: `UNamingTokensEditableText`.
- Dataless Mutable (Experimental): no matching class found.
- MetaHuman Calibration Diagnostics (experimental plugin, off): entry points not checked.
- nDisplay: no headline feature in 5.7; lens distortion now uses the scene view extension by default.
- Incremental cooking (Beta), USD through Interchange (Experimental), Rivermax BlueField-3 (hardware).

## Deprecated, removed or changed: check when going from 5.6 to 5.8

From [N57]:
- **Landscapes** without edit layers are converted on load and marked changed. Retopologize is gone. Blueprint brushes left Place Actors.
- **Composure:** `HoldoutComposite` is replaced by `CompositeCore`; the old Composure is legacy.
- **Control Rig Physics** is its own plugin.
- **Sequencer:** the `MovieSceneTextTrack` plugin is replaced by built-in tracks; view and work ranges are no longer saved in the asset.
- **Rendering:** Lumen mesh distance field tracing is being retired; clustered deferred shading cvars deprecated; `r.SubstrateBackCompatibility` removed; `r.VT.SplitPhysicalPoolSize` replaced by `r.VT.PageTableMode=2`; light max draw distance fades differently.
- **Path tracer:** the planet ground is hidden by default (`r.PathTracing.EnableAtmosphereGround`).
- **Import:** FBX into a level uses Interchange by default. The likely switch, found in source, is `Interchange.FeatureFlags.Import.FBX.ToLevel`.
- **Subtitles** must be remade. Legacy input mappings give warnings. In-editor-process cooking is planned for removal in 5.9.
- **C++:** targets need `BuildSettingsVersion.V6`; default compiler MSVC 14.44; VS 2026 (14.50) not supported in 5.7. Material FeatureLevel functions move to ShaderPlatform.

In 5.6 but missing by name in 5.8.4 [L] (removed in 5.7 or 5.8, not determined): `AnimNext*` (`UAF*` plugins now exist),
the `MassEntity` plugin (the engine module remains), `MobileFSR`, `TextureMediaPlayer`, `GizmoEdMode`,
`SkeletonTemplateFramework`, `RigLogicMutable`, `PackedAttributes`, `ADOSupport`, `TraceDataFilters`.

## Where a dedicated tool would truly help

1. **MetaHuman Creator (19).** Batch create, vary, rig, build and export. The strict open/close order and long-running steps make raw Python easy to get wrong. Feeds crowds and previz.
2. **New Composure (31).** Build a composite actor with camera, plate, keyer and shadow layer, then check it with a render. Many nested objects and no tool today.
3. **Retarget operations (9, 11).** Add floor, crotch, stretch and contact options to `retarget_setup`, judged by the foot measurements we already have.
4. **Movie Render Graph (38).** Add per-layer material changes, burn-ins and naming to `shot_render_graph`, since new render features are graph-only.
5. **PCG on 5.8 (22 to 27).** Replace the fixed node list with a live one, and run standalone graphs.

Next in line: Media Profile and Live Link stage setup (32, 33); the four view modes in `set_view_mode` (41, small);
hitch protection in `take_record` (36, small). Nanite foliage with wind (3, 4) can wait while it is experimental.

## Not verified

- Nothing was run. Every route is from source reading only.
- 5.7 is not installed, so "new since 5.6" cannot prove that a class arrived in 5.7 rather than 5.8.
- The announcement blog was not read (HTTP 403). The detailed 5.7 notes were read only in part.
- "Off" for plugins whose `.uplugin` has no EnabledByDefault key follows the usual engine rule; that rule was not checked in source.
- 5.8 labels were not found for Heterogeneous Volumes and SMAA. "5.7 label not recorded" means the label was not captured while reading, not that Epic gave none.
- Unproven routes: Pose Match column in Choosers, inspection view modes by script, Procedural Vegetation export, hair Dataflow node names, setting a base Material Parameter Collection, Scene State and Data Link authoring, Dataless Mutable.
- Whether MetaHuman auto-rig and texture requests need an Epic sign-in.
