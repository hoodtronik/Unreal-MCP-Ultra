# Unreal Engine 5.8: features and what BlueprintMCP can drive

Researched 2026-12-10 against the installed engine 5.8.4 (CL 58902052), compared with 5.6. **Nothing here was run in an editor.**

## How to read this

**Sources**
- **RN** = release notes: https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-5-8-release-notes?application_version=5.8 (without the version parameter the page served the 5.9 notes).
- **ANN** = announcement: https://forums.unrealengine.com/t/unreal-engine-5-8-released/2729274
- **MCPDOC** = https://dev.epicgames.com/documentation/unreal-engine/unreal-mcp-in-unreal-editor?application_version=5.8 (read through a summarising fetch)
- **E/** = `<UE install>\UE_5.8\Engine\`; **P/** = `E/Plugins/`.
- The marketing blog (unrealengine.com) returned 403 and was not read.

**Coverage tags** (one main tag per feature; a second route is in the text)
- **DEDICATED**: one of our tools targets it, at least in part.
- **PYTHON**: no dedicated tool; scriptable classes/functions found in headers, use `run_python`.
- **EPIC-MCP**: best route is an Epic toolset through `epic_call`.
- **CVAR/PROPERTY**: `set_cvar`, `set_actor_property`, or one property.
- **UI-ONLY/C++-ONLY**: no scripting entry point found.
- **UNKNOWN**: not established.

**"Reachable" means found in headers, not tested.** Python names are the usual conversion (`AddLayer` -> `add_layer`, class without U/A). Classes with neither `BlueprintType` nor exposed members may be missing from `unreal.*`; try `unreal.load_class(None, "/Script/Module.Class")`. Check first with `discover_python_class`.

"Plugin off" means not enabled by default: enable it and restart. Status words come from RN; the `.uplugin` flag is given where it disagrees.

## A. Rendering and lighting

### 1. MegaLights [DEDICATED]
- What: many shadowed dynamic lights at a roughly fixed cost.
- Status: production (RN). Off by default (`r.MegaLights.EnableForProject`=0; its help text still says experimental).
- Enable: project setting `bEnableMegaLights`; per volume `bMegaLights` + `bOverride_bMegaLights`; per light `bAllowMegaLights` and its MegaLights shadow method.
- Coverage: `set_renderer_mode` (megaLights), `get_renderer_state`, `set_light_property`.
- New: transmission, better translucency, IES in volumetrics, lighting channels, cloud shadows, debug views (`r.MegaLights.Debug`, `r.MegaLights.VisualizeRays`).
- Gotcha: needs hardware ray tracing and SM6.
- Source: RN; `E/Source/Runtime/Engine/Classes/Engine/RendererSettings.h`, `Scene.h`.

### 2. Lumen Lite (medium GI) [CVAR/PROPERTY]
- What: cheaper Lumen using an irradiance field; RN puts it at about twice the speed of High.
- Status: beta (RN). Selected by scalability level.
- Enable: `sg.GlobalIlluminationQuality 1` and `sg.ReflectionQuality 1`; underlying `r.Lumen.FinalGatherMethod=0`.
- Gotcha: no traced reflections, and skeletal meshes are absent from Lumen scene tracing. A 5.6 project on Medium will look different. Compare on the LED wall before choosing it.
- Source: RN; `E/Config/BaseScalability.ini`.

### 3. Fog Screen Space Scattering [CVAR/PROPERTY]
- What: blurs and glows the scene seen through height fog.
- Status: experimental (RN). Off per fog component.
- Enable: `ExponentialHeightFogComponent.bEnableFSSS`, plus `FSSSSpreadScale`, `FSSSBlurControl`, `FSSSSceneColorScatteringAmountScale`; global `r.Fog.ScreenSpaceScattering` (already 1).
- Coverage: component property. `shot_look` fog does not expose it.
- Gotcha: works with volumetric fog and local fog volumes, not clouds or heterogeneous volumes.
- Source: RN; `ExponentialHeightFogComponent.h`.

### 4. Substrate toon shading [PYTHON]
- What: ramp-based stylised (non-photoreal) shading.
- Status: experimental (RN). Needs Substrate with the blendable GBuffer.
- Entry: `UMaterialExpressionSubstrateToonBSDF`, asset `UToonProfile` made by `UToonProfileFactory`.
- Coverage: create the profile in Python. `add_material_expression` says it accepts any expression class, but this one is unverified.
- Source: RN; engine headers.

### 5. AxF measured materials into Substrate [PYTHON]
- What: imports scanned X-Rite materials.
- Status: plugin `InterchangeAxF` (runtime part) experimental, off.
- Entry: `UAxFTranslator`, `UAxFInterchangePipeline` through Interchange import (scripted import unverified).
- Gotcha: files must first be prepared for Unreal in X-Rite's software.
- Source: RN; P/Interchange.

### 6. Path tracer changes [DEDICATED]
- What: lower-memory NFOR denoising; backface culling is now always applied.
- Coverage: `shot_render_passes` (path_tracer).
- Gotcha: single-sided walls that rendered in 5.6 can vanish. Mark the material two-sided.
- Source: RN.

### 7. Accumulation DOF [PYTHON]
- What: film-quality depth of field made by rendering from many points on the lens; supports bokeh textures, swirl, anamorphic squeeze.
- Status: plugin `AccumulationDOF` experimental, off. For renders, not gameplay.
- Entry: `UAccumulationDOFComponent` on the cine camera (`NumSamples`, `DOFSplatSize`, `BokehTexture`...); render graph node `UMovieGraphAccumulationDOFModifierNode` (default 256 samples); `r.AccumulationDOF.*`.
- Coverage: `create_node_by_class` on the graph, or add the component. `shot_render_graph` has no option. **Gap.**
- Gotcha: time grows linearly with samples.
- Source: RN; P/VirtualProduction/AccumulationDOF.

### 8. Movie Render Graph [DEDICATED]
- What: node-based render setup with layers and collections.
- Status: production (RN). Plugin `MovieRenderPipeline` off.
- Coverage: `shot_render_graph` (beauty + clean plate only); anything else by `UMovieGraphConfig.create_node_by_class` / `add_labeled_edge`.
- Gotcha: Epic puts new render features in the graph, not the older preset system that `shot_render`, `shot_render_passes` and `shot_stills` use.
- Source: RN; P/MovieScene/MovieRenderPipeline; `Tools\python\ue_mrg.py`.

### 9. Render graph light modifier [PYTHON]
- What: changes light intensity, colour, shadows or channels per render layer without touching the level.
- Entry: `UMovieGraphLightModifierNode`. Also `UMovieGraphMaterialParameterCollectionModifierNode`, `UMovieGraphOutputBurnInNode`, new light-type collection queries, and optional warm-up per layer for Lumen.
- Coverage: graph nodes from Python. **Gap**, together with item 7.
- Source: RN; `P/MovieScene/MovieRenderPipeline/Source/MovieRenderPipelineCore/Public/Graph/Nodes`.

### 10. Render Queue "Basic" configuration [PYTHON]
- What: a short settings form instead of presets or graphs.
- Entry: `job.setup_basic_configuration()`, `set_config_mode`, `get_config_mode`, `UMoviePipelineBasicConfig`.
- Gotcha: Basic is the default for jobs added in the **UI**. Jobs from `allocate_new_job` still start in Preset mode (read in source), so our render tools should be unaffected. A script editing a job made in the UI must check the mode: `get_configuration()` can return a preset that is not active.
- Source: RN; `MoviePipelineQueue.h/.cpp`, `MovieRenderGraphEditorSettings.h`.

## B. Virtual production and media

### 11. nDisplay in Movie Render Graph [PYTHON]
- What: offline renders of an nDisplay wall with layers.
- Entry: `UDisplayClusterMovieGraphDeferredRenderPassNode`, `UDisplayClusterMovieGraphPathTracerRenderPassNode` (nDisplay plugin, off).
- Gotcha: the ICVFX inner camera is not supported yet (RN). Does not apply to a wall driven by disguise RenderStream without nDisplay.
- Source: RN; P/Runtime/nDisplay.

### 12. nDisplay cluster auto exposure [PYTHON]
- What: one metered exposure shared by the cluster.
- Entry: `AutoExposureSettings` in the ICVFX stage settings of the nDisplay configuration.
- Also new: cluster monitor panel (UI).
- Source: RN; `DisplayClusterConfigurationTypes_ICVFX.h`.

### 13. New Composure (Composite) [PYTHON]
- What: real-time compositing of camera plates with CG: keying, masks, shadows/reflections, colour.
- Status: plugin `Composite` beta, off. Different from the old `Composure` plugin, which still ships.
- Entry: `ACompositeActor` (`SetCameraActor`, `SetIsEnabled`, `CompositeLayers`); layers `UCompositeLayerPlate`, `UCompositeLayerMainRender`, `UCompositeLayerShadowReflection`...; passes for colour key, luma key, blur, dilation, masking, grading, OpenColorIO.
- Coverage: build layer objects in Python. No tool of ours or Epic's. **Gap.**
- Source: RN; P/Compositing/Composite.

### 14. Tiled Mipmap Video (TMV) [PYTHON]
- What: video format with tiles and mip levels, aimed at very large plates.
- Status: experimental (RN), `.uplugin` beta; `TmvMedia` and `TmvMediaUtils` off.
- Entry: render out with `UMovieGraphTmvEncoderNode`; convert existing footage with commandlet `-run=TmvMediaTranscode -AllowCommandletRendering`.
- Coverage: graph node from Python; the commandlet runs outside the editor. Transcoder job objects have no scripting functions. **Gap.**
- Gotcha: benefit not measured.
- Source: RN; P/Media/TmvMedia, TmvMediaUtils.

### 15. Media Profile and RTSP input [PYTHON]
- What: one asset for video inputs, outputs, timecode and genlock; network camera streams.
- Status: both plugins experimental, off.
- Entry: `UMediaProfile` (`MediaSources`, `MediaOutputs`, `TimecodeProvider`, `CustomTimeStep`), `URtspMediaSource`.
- Gotcha: Media Profile existed in 5.6; in 5.8 it is its own plugin.
- Source: RN; plugin headers.

### 16. Live Link Hub and devices [PYTHON]
- What: standalone app for mocap/device data, with device control.
- Status: production (ANN); `.uplugin` still says beta, off.
- Entry: editor side `ULiveLinkBlueprintLibrary`, `ULiveLinkPreset`, `ULiveLinkMessageBusFinder`, `ULiveLinkDeviceSubsystem`.
- Gotcha: no scripting functions were found in the Hub app itself. Only the editor side is reachable.
- Source: ANN, RN; Live Link plugins.

### 17. Mocap Manager [PYTHON]
- What: stage, performers, props and takes for a mocap day.
- Status: beta; plugin `PerformanceCaptureWorkflow` off.
- Entry: `UPerformanceCaptureSettings`, `UPCapSessionTemplate`, `UPCapDataTable`, `UPCapPropComponent`.
- Coverage: partial; assets and settings only, the panel is UI. `take_record` covers plain recording.
- Source: RN; plugin headers.

### 18. Remote Control: new security default [CVAR/PROPERTY]
- What: web/OSC/DMX control of properties; no longer beta.
- Gotcha: `bAllowAnyRemoteFunctionCall` is false, so **remote function calls that worked in 5.6 can be refused** until allow-listed. Prefer the allow list to switching the protection off.
- Source: RN; Remote Control settings header.

### 19. OpenColorIO 2.5 / ACES 2.0 [UNKNOWN]
- What: library updated to 2.5.1, with built-in ACES 2.0 transforms and a menu of built-in configurations.
- Coverage: scripting of the configuration asset was not checked.
- Gotcha: changing the config or transform changes the picture; compare on the wall.
- Source: RN.

### 20. Motion Design suite leaves beta [UNKNOWN]
- What: broadcast graphics: cloners, effectors, 3D text, material designer.
- Status: main plugins lost the beta flag; SVG import and Scene State became beta.
- Coverage: no tool of ours; per-class scripting not checked.
- Source: RN; `.uplugin` comparison 5.6/5.8.

## C. Animation and Sequencer

### 21. Sequencer Animation Mixer [EPIC-MCP]
- What: layers clips, Control Rig and transitions in one track.
- Status: plugin `MovieSceneAnimMixer` experimental, off (`MovieSceneMixedControlRig` too).
- Coverage: Epic `SequencerAnimMixerToolset` (add animation, layers, transitions, decorations); or Python `UMovieSceneAnimMixerTrackExtensions` (`AddLayer`, `AddAnimation`, `AddChildTrackToLayer`).
- Gotcha: that toolset is **not** part of `AllToolsets`; enable it separately.
- Source: RN; P/Experimental/MovieSceneAnimMixer, P/Experimental/Toolsets.

### 22. Auto-bake to a linked animation [PYTHON]
- What: keeps an anim sequence updated from a Control Rig performance.
- Entry: `ControlRigSequencerEditorLibrary.add_auto_bake`, `get_or_create_linked_anim_track`, `get_linked_anim_track`. `add_auto_bake` is not in 5.6.
- Coverage: Python; `anim_bake` remains the one-off bake.
- Source: RN; `ControlRigSequencerEditorLibrary.h`.

### 23. Direct Mesh Controls [UI-ONLY/C++-ONLY]
- What: animate by clicking the character's surface instead of control shapes.
- Status: plugin `DirectMeshControl` experimental, off. No scripting functions found.
- Use `pose_set_controls` and the other `pose_*` tools.
- Source: RN; P/Experimental/Animation/DirectMeshControl.

### 24. Control Rig Physics [PYTHON]
- What: physics secondary motion inside a rig.
- Status: beta, now on by default.
- Entry: rig nodes (solver, body, joint, control) added through the RigVM controller; or Epic `ControlRigTools`.
- Gotcha: not established that `cr_build` accepts these nodes.
- Source: RN; plugin headers.

### 25. Control Rig Dynamics [PYTHON]
- What: lighter particle-based secondary motion.
- Status: plugin `ControlRigDynamics` experimental, off. RN claims about 5x faster than the physics route.
- Entry and gotcha: as item 24.
- Source: RN; plugin headers.

### 26. Retarget override sets and foot handling [PYTHON]
- What: named variations of retarget settings that can inherit; better floor contact.
- Entry: `IKRetargeterController` (`AddNewRetargetOverrideSet`, duplicate, rename, set parent); batch retarget takes override set names. Not in 5.6.
- Coverage: `retarget_setup` / `retarget_animations` do the basic job without override sets.
- Gotcha: the IK operation was split into several (blend to source, scale goals, offset goals). Scripts looking for old settings need checking. Reordering sets is C++ only.
- Source: RN; `IKRetargeterController.h`.

### 27. Rig Mapper [UNKNOWN]
- What: converts facial curves between standards, such as ARKit and MetaHuman.
- Status: beta (RN); `.uplugin` experimental, off. `RigMapperOp` is a new companion plugin.
- Scripting not established.
- Source: RN.

### 28. Unreal Animation Framework (UAF) [PYTHON]
- What: Epic's new animation system, beside Animation Blueprints.
- Status: experimental, off. Renamed from AnimNext.
- Entry: `UUAFComponent`, `UAnimNextController`, `UAnimNextAnimationGraphLibrary`. Partial.
- Gotcha: our `anim_bp_*` tools target Animation Blueprints, not UAF.
- Source: RN; UAF plugins.

### 29. Sequencer audio bus tracks [PYTHON]
- What: key mix levels on control buses from the timeline.
- Entry: `UMovieSceneAudioControlBusTrack`, `UMovieSceneAudioControlBusMixTrack` (plugin `AudioModulation`, off).
- Coverage: no dedicated tool; `seq_audio` is for audio on the timeline.
- Source: RN; P/Runtime/AudioModulation.

### 30. Sequencer behaviour changes [DEDICATED]
- What: more animatable things (overlay material, lighting channels), and a new evaluation path for Control Rig tracks.
- Coverage: `seq_property`, `seq_tracks`, `validate_sequence` (the new track types themselves not checked).
- Gotchas: fall back with `ControlRig.UseLegacySequencerTemplate true` if a rig plays differently. Pausing the game now pauses the sequencer clock (`Sequencer.AllowPausedClock 0` restores the old way): **check this on LED games**. CineCamera sensor aspect ratio can no longer be keyed.
- Source: RN.

### 31. Cinematic Assembly Tools [PYTHON]
- What: shot/sequence templates with naming rules and metadata.
- Status: experimental.
- Entry: `UCineAssemblyEditorFunctionLibrary` (`CreateAssembly`, `CreateSchema`, `AddSubAssemblyTemplate`, `EvaluateTokenString`), `UProductionFunctionLibrary`.
- Coverage: `seq_master` builds a plain master sequence without this.
- Source: RN; plugin headers.

## D. MetaHumans and crowds

### 32. MetaHuman Crowd and Collections [PYTHON]
- What: many varied MetaHumans from shared parts, switching from full actors to instanced meshes by distance, on Mass.
- Status: plugin `MetaHumanCrowd` experimental, off.
- Entry: `UMetaHumanCollection` (+factory), `UMetaHumanCharacterPalette.TryAddItemFromWardrobeItem`, `UMetaHumanInstance` (`SetMetaHumanCollection`, `SetSingleSlotSelection`, `Assemble`), `AMetaHumanMassSpawner`, `UMetaHumanMassRepresentationSubsystem`, `UMetaHumanCrowdStatsLibrary`; plugin content `BP_CrowdPipeline`, `BP_CrowdActor`.
- Coverage: partial. **`UMetaHumanCollection::Build` and `SetPipeline` are not exposed to scripting**, so a full tool probably needs a small C++ route. Our `riot_*` tools are a separate Mass crowd. **Top gap.**
- Gotcha: measure the cost against a vertex-animation-texture crowd before replacing one.
- Source: RN; P/MetaHuman/MetaHumanCrowd, P/MetaHuman/MetaHumanCharacter.

### 33. Instanced skinned meshes [PYTHON]
- What: many animated skeletal instances from one component.
- Entry: `UInstancedSkinnedMeshComponent` (`AddInstance(s)`, `SetInstanceAnimationIndex`, `SetTransformProvider`); a PCG spawner too.
- Status: class already in 5.6; 5.8 adds an optional collision mode.
- Gotcha: that collision uses the reference pose, not the animated one.
- Source: RN; `InstancedSkinnedMeshComponent.h`.

### 34. MetaHuman Creator and Mesh to MetaHuman [PYTHON]
- What: build MetaHumans in the editor; 5.8 fits a whole body from a mesh of any topology.
- Status: plugin `MetaHumanCharacter` beta, off.
- Entry: `UMetaHumanCharacterEditorSubsystem`: `TryAddObjectToEdit`, `ConformToTargetMeshes` and `AlignToTargetMeshes` (the header describes both as Python-friendly blocking wrappers), `CommitPosedStateAsAPose`, `RequestAutoRigging`, `RequestTextureSources`, `CanBuildMetaHuman`, `BuildMetaHuman`, `SpawnMetaHumanActor`.
- Coverage: Python. Epic `MetaHumanGenerator` only does create, begin/end edit, body shape, eye colour and skin tone, and is not in `AllToolsets`.
- Gotcha: the conform parameter struct definition was not located, so filling it from Python is unverified.
- Source: RN; `MetaHumanCharacterEditorSubsystem.h`.

### 35. Body animation from one video camera [PYTHON]
- What: markerless body capture from ordinary footage.
- Status: experimental (RN). Separate Fab plugin `MetaHumanBodyTracker`.
- Entry: `UMetaHumanPerformance` (`bBodyTracking`, `BodyHeight`, `bAutoBodyHeight`, `StartPipeline`, `ExportAnimation`), `UMetaHumanPerformanceExportUtils`. Epic's examples: `P/MetaHuman/MetaHumanAnimator/Content/Python/` (`create_capture_data.py`, `process_monocular_performance.py`, `export_performance.py`).
- Coverage: Python. **Gap**, close to our image-to-pose work.
- Gotcha: one actor, Windows, offline. Epic's monocular example does not mention body; set that property yourself.
- Source: RN; `MetaHumanPerformance.h`.

### 36. Mutable character customisation [UNKNOWN]
- What: merges clothing/body parts into optimised characters at runtime.
- Status: production (RN); `.uplugin` still beta, off. Scripting not checked.
- Source: RN.

## E. Worlds and procedural content

### 37. Mesh Terrain [PYTHON]
- What: terrain from real meshes instead of a heightfield, edited by non-destructive modifiers.
- Status: experimental. Plugins `MeshPartition` and `MeshTerrainMode` off.
- Entry: `AMeshPartition`, `UMeshPartitionDefinition`, `AModifierActor`; spline, noise, boolean, texture patch, mesh projection modifiers (`BP_SetSplineComponent`, `UpdateFromMesh`, `UpdateFromTexture`, `BP_BindToNearestMeshPartition`).
- Coverage: partial. Modifiers look scriptable; creating the base, importing a heightmap and sculpting are interactive tools. Our `landscape_*` tools target Landscape, not this.
- Gotcha: experimental; avoid for a show environment for now.
- Source: RN; P/Experimental/MeshPartition.

### 38. PCG [DEDICATED]
- What: procedural placement; 5.8 adds manual edits of generated results, richer attributes, faster GPU scatter.
- Status: plugin is now on by default and not beta (5.6: beta, off).
- Coverage: `create_pcg_graph`, `add_pcg_node`, `connect_pcg_nodes`, `set_pcg_node_property`, `execute_pcg_graph`, `pcg_*_user_param`; also Epic `PCGToolset`.
- Gotcha: manual editing is a UI tool.
- Source: RN; P/PCG.

### 39. Python inside PCG graphs [PYTHON]
- What: a PCG node that runs a Python script.
- Status: plugin `PCGPythonInterop` beta, off.
- Entry: `UPCGExecutePythonScriptSettings`, `UPCGPythonDataProcessorSettings`, `UPCGPythonDataBridge`.
- Coverage: `add_pcg_node` with that class may work; unverified.
- Source: RN; plugin headers.

### 40. Procedural Vegetation Editor [UI-ONLY/C++-ONLY]
- What: grow trees and plants inside Unreal. From 5.7; 5.8 adds growth, seeds and extraction from a mesh or image.
- Status: experimental, off. Classes are mostly private; only minor scripting functions found.
- Source: RN; P/Experimental/ProceduralVegetationEditor.

### 41. Nanite assemblies and Dynamic Wind [PYTHON]
- What: compose large Nanite foliage from shared parts; wind for it.
- Status: experimental plugins, off.
- Entry: `UNaniteAssemblyStaticMeshBuilder` / `UNaniteAssemblySkeletalMeshBuilder` (begin, `AddAssemblyPart`, finish); `UDynamicWindSubsystem.UpdateWindParameters`, `UDynamicWindBlueprintLibrary`.
- Source: RN; plugin headers.

### 42. FastGeo streaming [CVAR/PROPERTY]
- What: lighter streaming of static geometry in World Partition; now also decals and lights.
- Status: experimental, off.
- Enable: `UFastGeoTransformerSettings` and the World Partition runtime cell transformer.
- Gotcha: config file is now `DefaultFastGeoStreaming.ini`.
- Source: RN; plugin headers.

### 43. Partial HLOD builds [PYTHON]
- What: rebuild distant proxies only for chosen actors or a volume.
- Entry: `UWorldPartitionHLODBlueprintLibrary` (`BuildHLODForActors`, `BuildHLODForVolume`).
- Source: RN; engine header.

### 44. Celestial Vault [PYTHON]
- What: sun, moon, planets and stars for a place and date.
- Status: beta (was experimental).
- Entry: `ACelestialVaultDaySequenceActor`.
- Gotcha: replace existing actors with new ones after upgrading.
- Source: RN.

## F. Editor, AI and other systems

### 45. Epic's MCP server [EPIC-MCP]
- What: Epic's own AI tool server inside the editor.
- Status: experimental; plugin `ModelContextProtocol` off.
- Enable: that plugin plus `AllToolsets`, then Auto Start Server or `ModelContextProtocol.StartServer`. Port 8000.
- Coverage: our `epic_toolsets`, `epic_describe`, `epic_call`.
- Gotcha: local only, no authentication; do not expose it. Do not overlap calls.
- Source: MCPDOC; engine plugin headers.

### 46. Semantic asset search [EPIC-MCP]
- What: find assets by meaning or similarity.
- Status: experimental, off.
- Coverage: Epic `USemanticSearchToolset` (`Search`, `FindSimilar`).
- Source: RN; P/Experimental/Toolsets.

### 47. Sandboxed editing [UI-ONLY/C++-ONLY]
- What: try changes apart from the real project files, then keep or drop them.
- Status: `FileSandbox` beta, `SandboxedEditing` experimental; both off. No scripting functions found.
- Would be a good safety net for agents if it becomes scriptable.
- Source: RN; plugin headers.

### 48. Dataflow and Chaos Cloth assets [EPIC-MCP]
- What: node graphs for cloth, destruction and simulation assets.
- Status: production (RN). Dataflow on; `ChaosClothAsset` off.
- Coverage: Epic `DataflowAgent` (create graph, add and connect nodes) and `ChaosClothAssetToolset` (not in `AllToolsets`).
- Source: RN; P/Experimental/Toolsets.

### 49. Niagara Nanite and UI renderers [PYTHON]
- What: particles drawn as Nanite meshes or inside UI.
- Status: experimental plugins, off.
- Entry: `UNiagaraNaniteRendererProperties`.
- Coverage: `add_niagara_renderer` only lists sprite, mesh, ribbon and light, so this needs Python (unverified) or a small extension.
- Source: RN; plugin headers.

### 50. Interchange: USD and the new FBX reader [PYTHON]
- What: USD import through Interchange: production for assets, experimental for levels (RN). Optional uFBX reader is experimental.
- Entry: Interchange import from Python (not checked in detail); `bUseUfbxParser` (default false) in the FBX translator settings.
- Coverage: `anim_fbx`, `skel_fbx`, `seq_fbx` for FBX; no USD tool.
- Source: RN; `InterchangeFbxTranslator.h`.

### 51. Audio: insights, subtitles, MetaSound [DEDICATED]
- What: Audio Insights is production and on; subtitles and the waveform editor are beta.
- Coverage: `metasound_*`, `audio_report`, `audio_setup`, `sound_render` cover normal sound work, not the new panels or subtitles.
- Source: RN.

### 52. Gameplay: StateTree, Mover, Iris, Mass [EPIC-MCP]
- What: StateTree starting states; Chaos Mover replaces Physics Mover; Iris networking production-ready per RN (`.uplugin` beta, off); Mass moved into the engine.
- Coverage: Epic `StateTreeToolset` for StateTree. No toolset found for Mover, Iris or Mass.
- Source: RN; P/Experimental/Toolsets.

**Gaussian splats:** RN has no mention of them. Continue with NanoGS, after checking for a 5.8 build.

## Epic toolset plugins and what they cover

All in `P/Experimental/Toolsets`, all experimental and off. `AllToolsets` enables most, but **not** MetaHumanGenerator, SequencerAnimMixerToolset, ChaosClothAssetToolset, LiveCodingToolset, MVVMToolset. Names below are shortened; use the folder names there, or `epic_toolsets`.

| Toolset plugin | Covers | Features above |
|---|---|---|
| Editor | actors, assets, Blueprints, materials, meshes, textures, data tables, logs | general |
| AnimationAssistant | Sequencer, Control Rig, keys, conditions, custom bindings, import/export | 24, 25, 30 |
| SequencerAnimMixer | Animation Mixer | 21 |
| MetaHumanGenerator | basic MetaHuman creation | 34 |
| PCG | PCG graphs, instant graphs | 38 |
| Niagara | systems, components, info | 49 (renderer types not checked) |
| DataflowAgent, ChaosClothAsset | Dataflow, cloth | 48 |
| SemanticSearch | asset search | 46 |
| StateTree, AIModule, GAS, WorldConditions, Conversation, GameplayTags, GameFeatures, DataRegistry | gameplay | 52 |
| Physics, UMG, MVVM, SlateInspector | physics assets, UI; SlateInspector can drive editor UI | fallback for UI-only items |
| ConfigSettings, Plugin, LiveCoding, AutomationTest, MCPClient | project and development | 45 |

**No Epic toolset plugin** was found for Movie Render Queue/Graph, Composite, nDisplay, media/TMV, Live Link, MetaHuman Crowd or Mesh Terrain.

## Moving a 5.6 project to 5.8: what can break

**Plugins**
- Third-party plugins need a 5.8 build. RenderStream-UE has one (`Release_RS2.0-UE5.8_*`). **No 5.8 build of NanoGS was found.** Check every other marketplace plugin the project uses.
- Gone or renamed: AnimNext* (now UAF*), RigLogicAnimNext (RigLogicUAF), MassEntity (code now in engine), GizmoEdMode, PackedAttributes, SkeletonTemplateFramework, RigLogicMutable, TextureMediaPlayer, TraceDataFiltering, MobileFSR, ADOSupport. Expect a missing-plugin message if a `.uproject` enables one.
- Deprecated: RawInput (use Game Input), LightWeightInstancesEditor, PhysicsMover (use ChaosMover).

**Picture changes**
- `r.Lumen.CachedLightingPreExposure` (5.6 default 8) and the real-time sky capture equivalent are replaced by `r.EyeAdaptation.CachedLightingPreExposure` (default 4). Recheck lighting.
- `r.Lumen.HeightFog` is now 1, so fogged reflections look different.
- Medium GI is now Lumen Lite (item 2); High GI sampling changed as well.
- Path tracer culls backfaces (item 6). SSGI is deprecated in favour of Lumen.
- Only if the project had set `r.SSProfiles.Transmission.UseLegacy` to 0: reduce the new transmission distance scale of subsurface profiles by 10 to stay close to the old look (RN).
- `r.Water.SingleLayer.ForceVelocity` -> `r.Water.SingleLayer.VelocityOutputPass`. `r.Lumen.Supported.SM5` removed.

**Sound**
- Windows now uses WASAPI. To go back: `[Audio] AudioMixerModuleName=AudioMixerXAudio2` in `Config/Windows/WindowsEngine.ini`. Test multichannel stage output.
- Attenuation submix sends may become audible; voice limiting by relative render cost is on.

**MetaHumans**
- DNA assets changed class (`UDNAAsset` -> `UDNA`). Convert with commandlet `-run=ConvertLegacyDNAAssets -PathFilter=/Game/MetaHumans -ResaveDNA -Verbose`; run with `-DryRun` first, on a backup.

**Scripts and tools**
- Python functions returning several values now return them in **declaration order**; the order was reversed before. Check every tuple unpacking in shared scripts.
- Control Rig `find_control`, `find_bone`, `find_null` are deprecated for scripting. **Our code uses `find_control(...).settings`** in `Tools\python\ue_posing.py` (lines 147-150) and `Tools\src\skills\previz-sequencer.ts` (line 61). It still exists in 5.8; the replacement is `GetControlSettings`.
- Asset/Actor Action Utilities must fill `SupportedClasses`.
- `landscape.ForceLayersUpdate` -> `landscape.ForceLayersFullUpdate`.
- Remote Control function calls (item 18); Sequencer clock and sensor aspect (item 30).

**Building C++**: at least Visual Studio 2022 17.14, MSVC 14.38, Windows SDK 22621; VS 2026 / MSVC 14.50 recommended.

## Where a dedicated tool would help this team most

1. **MetaHuman crowd builder**: make a collection, add characters and clothing, build, spawn, report cost. The build step probably needs C++.
2. **Extend `shot_render_graph`**: Accumulation DOF, per-layer light changes, more layers. All graph nodes, so Python is probably enough.
3. **Video to body animation**: footage in, processed performance, exported animation, then existing retarget tools. Python, with Epic's examples to start from.
4. **Composite setup**: plate, keyer, camera and layers in one call with a rendered check.
5. **LED media preparation**: transcode to TMV, create the media source, check playback.

Next: a **5.6 to 5.8 upgrade checker** (plugins, cvars, DNA, audio, Remote Control). Cheap, and useful before the move to 5.8. Animation Mixer does not need our own tool, since Epic covers it.

## Not verified

- Nothing was run. Every class and function is header/source evidence only.
- The marketing blog (403), and any docs page not listed under Sources.
- Scripting for Mutable, Rig Mapper, Motion Design and OpenColorIO.
- Filling the Mesh to MetaHuman conform parameters from Python.
- Whether `cr_build` accepts physics/dynamics nodes, `add_material_expression` the toon node, `add_pcg_node` the Python nodes.
- Performance claims are Epic's. Status conflicts between text and `.uplugin` flags: Live Link Hub, Mutable, Iris, TMV, Rig Mapper.
