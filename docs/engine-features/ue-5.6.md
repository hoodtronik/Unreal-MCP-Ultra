# Unreal Engine 5.6: new features and how our MCP server reaches them

Research date 2026-12-10. Engine checked: 5.6.1 (CL 44394996) at `<UE install>\UE_5.6`. Server checked: this repo (381 tool registrations found by text search).

**Nothing here was run in an editor.** "Reachable" means the class or function was found in engine headers. "In stubs" means the class also appears in the generated Python API file of at least one 5.6 project, which is stronger evidence.

## Sources

- **RN**: official release notes, https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-5-6-release-notes?application_version=5.6&lang=en-US . "What's New" and the upgrade notes were read; the long detailed lists were searched by keyword and only partly read.
- **FORUM**: Epic's announcement, https://forums.unrealengine.com/t/unreal-engine-5-6-released/2538952 , used because the official blog page refused access (403). Read through a page summariser.
- Local paths are relative to `<UE install>\UE_5.6\Engine\`.

## Coverage labels (one main label per feature)

| Label | Meaning | Count |
|---|---|---|
| DEDICATED | We have a tool for it, or for its main use | 11 |
| PYTHON | Scriptable with `run_python` | 24 |
| CVAR/PROPERTY | Reached by setting a cvar or property | 9 |
| UI-ONLY/C++-ONLY | No scripted route to the feature itself found in 5.6 | 5 |
| UNKNOWN | Could not be determined | 0 |
| **Total** | | **49** |

"Not on by default" = the plugin file does not turn it on (set to false, or not stated). A project or another plugin may still enable it. "Label not recorded" = no experimental/beta/production label was established; do not read it as production-ready.

## Quick index

| # | Feature | Coverage |
|---|---|---|
| 1 | Lumen hardware ray tracing speed-up | DEDICATED |
| 2 | MegaLights improvements | DEDICATED |
| 3 | Virtual shadow map optimisations | DEDICATED |
| 4 | Path tracer updates | DEDICATED |
| 5 | Substrate materials | DEDICATED |
| 6 | Petzval lens bokeh | CVAR/PROPERTY |
| 7 | Heterogeneous volumes (smoke, fire, clouds) | PYTHON |
| 8 | GPU Profiler 2.0 | CVAR/PROPERTY |
| 9 | First person rendering | CVAR/PROPERTY |
| 10 | Instanced skinned meshes and animation banks (crowds) | PYTHON |
| 11 | Fast Geometry Streaming | CVAR/PROPERTY |
| 12 | Smoother level streaming settings | CVAR/PROPERTY |
| 13 | World Bookmarks | UI-ONLY/C++-ONLY |
| 14 | Landscape batched merge | CVAR/PROPERTY |
| 15 | Celestial Vault | PYTHON |
| 16 | PCG on the GPU and new nodes | DEDICATED |
| 17 | Multithreaded PCG execution and frame budgets | CVAR/PROPERTY |
| 18 | PCG Biome Core V2 | PYTHON |
| 19 | Retargeting as a stack of operations | DEDICATED |
| 20 | Tween tools, curve editor and anim layers | DEDICATED |
| 21 | Motion trails rewrite | DEDICATED |
| 22 | Sequencer Navigation Tool and proxy bindings | UI-ONLY/C++-ONLY |
| 23 | Sequencer Anim Mixer and stitch track | PYTHON |
| 24 | Relative time scaling from localised audio | UI-ONLY/C++-ONLY |
| 25 | Gameplay Cameras rigs in Sequencer | PYTHON |
| 26 | Control Rig Physics | PYTHON |
| 27 | Locomotor | PYTHON |
| 28 | Sculpt morph targets in editor | PYTHON |
| 29 | Bake sequence characters to Geometry Cache | UI-ONLY/C++-ONLY |
| 30 | MetaHuman Creator inside the editor | UI-ONLY/C++-ONLY |
| 31 | MetaHuman Animator: face animation from audio, video or depth | PYTHON |
| 32 | MetaHuman Live Link (webcam or microphone) | PYTHON |
| 33 | Take Recorder subsystem | DEDICATED |
| 34 | Mocap Manager | PYTHON |
| 35 | Cinematic Assembly Tools | PYTHON |
| 36 | nDisplay failover and DLSS | CVAR/PROPERTY |
| 37 | Cloners and Effectors | PYTHON |
| 38 | Photoshop layer import | PYTHON |
| 39 | Electra Protron player and Media Plate holdout | PYTHON |
| 40 | NDI input | PYTHON |
| 41 | Quick Render | PYTHON |
| 42 | Movie Render Graph: tiling and 360 panoramas | PYTHON |
| 43 | Movie Render Graph: MP4, ProRes, multipart EXR | PYTHON |
| 44 | Interchange import (FBX, glTF, USD) | PYTHON |
| 45 | Geometry Script additions | PYTHON |
| 46 | Texture Graph | PYTHON |
| 47 | Dataflow cloth, outfits and destruction | PYTHON |
| 48 | Audio scrubbing in Sequencer | CVAR/PROPERTY |
| 49 | MetaSound updates | DEDICATED |

## Rendering and lighting

### 1. Lumen hardware ray tracing speed-up
Ray traced global illumination and reflections cost less CPU; Epic now aims it at the same frame budget as the software mode.
- Status: No experimental/beta label in RN
- Enabled by: Core. `r.Lumen.HardwareRayTracing` code default 1; needs project ray tracing support
- Entry points: `r.Lumen.HardwareRayTracing`, `r.Lumen.HardwareRayTracing.LightingMode` (0)
- Coverage: **DEDICATED**. `set_renderer_mode` (hardwareRayTracing), `get_renderer_state`, `configure_post_process` (Lumen quality)
- Source: RN
- Gotcha: The firefly filter is stronger (`r.Lumen.ScreenProbeGather.MaxRayIntensity` 10, was 40), so light from small bright emitters may look different from 5.5.

### 2. MegaLights improvements
Many shadow-casting lights at a nearly fixed GPU cost; 5.6 adds hair support and a choice of ray traced or virtual shadow maps.
- Status: Experimental (tooltip in local `RendererSettings.h`)
- Enabled by: Core, off. `r.MegaLights.EnableForProject`=0
- Entry points: `bEnableMegaLights` in `URendererSettings`; `r.MegaLights.DownsampleFactor` (2), `.DefaultShadowMethod`, `.Volume`
- Coverage: **DEDICATED**. `set_renderer_mode` (megaLights); fine tuning by `set_cvar`
- Source: RN; Source/Runtime/Engine/Classes/Engine/RendererSettings.h
- Gotcha: There is no `r.MegaLights.Enable`. Post-process volumes and single lights can override it. The tooltip says directional lights are unsupported while RN mentions directional work: check visually.

### 3. Virtual shadow map optimisations
Cheaper high-detail shadows.
- Status: No label in RN
- Enabled by: Core. `r.Shadow.Virtual.Enable` code default 0, normally set by project config
- Entry points: `r.Shadow.Virtual.*`
- Coverage: **DEDICATED**. `set_renderer_mode` (virtualShadowMaps)
- Source: RN
- Gotcha: Check the live value, not the code default.

### 4. Path tracer updates
Faster on supported cards; better volume lighting on translucent materials; depth fade works.
- Status: No label found
- Enabled by: Core; needs hardware ray tracing. `r.PathTracing.ShaderExecutionReordering` on
- Entry points: Path tracer view mode; `UMovieGraphPathTracerRenderPassNode`
- Coverage: **DEDICATED**. `shot_render_passes` (path_tracer), `set_renderer_mode`
- Source: RN

### 5. Substrate materials
Layered material system that replaces fixed shading models.
- Status: Beta (RN and project setting text)
- Enabled by: Core, off. `r.Substrate`=0
- Entry points: `UMaterialExpressionSubstrateSlabBSDF` and others (in stubs)
- Coverage: **DEDICATED**. `add_material_expression`, `connect_material_pins`, `get_material_graph`; turning it on is a project setting
- Source: RN; Source/Runtime/Engine/Public/Materials/MaterialExpressionSubstrate.h
- Gotcha: Switching it on needs a restart and full shader recompile (general knowledge, not checked). Do not toggle it in a show project.

### 6. Petzval lens bokeh
Swirly, vintage-lens background blur.
- Status: No label in RN
- Enabled by: Core; amount 0 = off
- Entry points: `PostProcessSettings`: `DepthOfFieldPetzvalBokeh`, `DepthOfFieldPetzvalBokehFalloff`, plus exclusion box extents and radius
- Coverage: **CVAR/PROPERTY**. Set on the CineCamera post-process settings by `run_python`; `shot_look` does not expose it
- Source: RN; Source/Runtime/Engine/Classes/Engine/Scene.h
- Gotcha: Each value also needs its `bOverride_...` flag, otherwise nothing changes.

### 7. Heterogeneous volumes (smoke, fire, clouds)
Real 3D smoke and fire from volume files or Niagara.
- Status: the 5.6 notes say production-ready, the 5.7 notes say Beta. Treat as Beta
- Enabled by: Core. `r.HeterogeneousVolumes`=1
- Entry points: `AHeterogeneousVolume`, `UHeterogeneousVolumeComponent` (`SetFrame`, `SetFrameRate`, `Play`, `SetLooping`, `StepFactor`)
- Coverage: **PYTHON**. `unreal.HeterogeneousVolumeComponent` (in stubs)
- Source: RN; Source/Runtime/Engine/Classes/Components/HeterogeneousVolumeComponent.h
- Gotcha: Shadows are off by default: `r.HeterogeneousVolumes.Shadows`=0.

### 8. GPU Profiler 2.0
One consistent set of GPU timings in Stats, ProfileGPU and Insights.
- Status: Label not recorded
- Enabled by: Core
- Entry points: Console `ProfileGPU`, `r.ProfileGPU.*`, `Trace.Start`, `Trace.File`
- Coverage: **CVAR/PROPERTY**. `exec_command` ProfileGPU, then `get_output_log`. `perf_capture` and `get_frame_timing` do not give a GPU pass breakdown
- Source: RN; Source/Runtime/Core/Private/ProfilingDebugging/TraceAuxiliary.cpp
- Gotcha: Output is a long log table; filter with `r.ProfileGPU.Root` or `.Pattern`.

### 9. First person rendering
Separate field of view and scale for hands and props so they do not clip into walls.
- Status: Beta (RN)
- Enabled by: Core; set per camera and component
- Entry points: `UCameraComponent`: `bEnableFirstPersonFieldOfView`, `FirstPersonFieldOfView`, `bEnableFirstPersonScale`, `FirstPersonScale`; `FirstPersonPrimitiveType` on primitives
- Coverage: **CVAR/PROPERTY**. `run_python` on the component
- Source: RN; Source/Runtime/Engine/Classes/Camera/CameraComponent.h
- Gotcha: Only relevant to first-person games.

### 10. Instanced skinned meshes and animation banks (crowds)
Many skeletal characters drawn as instances playing shared clips; alternative to vertex-animation textures.
- Status: UNVERIFIED: in RN I found only the PCG spawner node; treat as experimental
- Enabled by: Core. `r.Nanite.AllowSkinnedMeshes`=1, `r.SkinnedMesh.RenderNanite`=1
- Entry points: `UInstancedSkinnedMeshComponent` (`AddInstance`, `AddInstances`, `SetCustomDataValue`), `UAnimBank`, `UAnimBankFactory`, `UPCGSkinnedMeshSpawnerSettings`
- Coverage: **PYTHON**. All four are in stubs; the PCG node also through `add_pcg_node`
- Source: RN (PCG); Source/Runtime/Engine/Classes/Components/InstancedSkinnedMeshComponent.h; Classes/Animation/AnimBank.h
- Gotcha: Cost and hair support against the current VAT crowd are unmeasured.

## Worlds

### 11. Fast Geometry Streaming
Streams static scenery of big worlds in and out with fewer hitches.
- Status: Experimental (RN)
- Enabled by: Plugin `FastGeoStreaming`, off
- Entry points: `UFastGeoWorldPartitionRuntimeCellTransformer`, added to `RuntimeCellsTransformerStack` (World Partition setup); `FastGeo.*` cvars
- Coverage: **CVAR/PROPERTY**. Property of the level's `WorldPartition` object; writing that array from Python is unverified
- Source: RN; Source/Runtime/Engine/Public/WorldPartition/WorldPartition.h
- Gotcha: World Partition levels only.

### 12. Smoother level streaming settings
Spreads loading work over frames.
- Status: Experimental (RN)
- Enabled by: Cvars
- Entry points: `wp.Runtime.UpdateStreaming.EnableAsyncUpdate`, `LevelStreaming.AsyncRegisterLevelContext.Enabled`, `s.UseUnifiedTimeBudgetForStreaming`, `p.Chaos.EnableAsyncInitBody`
- Coverage: **CVAR/PROPERTY**. `set_cvar`; keep permanent values in DefaultEngine.ini
- Source: RN; Source/Runtime/Engine/Private/WorldPartition/WorldPartitionStreamingPolicy.cpp
- Gotcha: Judge in a packaged or -game run, not in the editor.

### 13. World Bookmarks
Saved editor states and viewpoints for a world.
- Status: Label not recorded
- Enabled by: Core editor
- Entry points: `UWorldBookmark`, no Blueprint functions, not in stubs
- Coverage: **UI-ONLY/C++-ONLY**. Nearest tool: `set_viewport_camera`
- Source: RN; Source/Editor/WorldBookmark

### 14. Landscape batched merge
Faster, lighter terrain layer editing.
- Status: Label not recorded
- Enabled by: On: `landscape.EditLayersLocalMerge.Enable`=2 (0 = off)
- Entry points: Same cvar; `landscape.EditLayersLocalMerge.MaxResolutionPerRenderBatch`
- Coverage: **CVAR/PROPERTY**. `set_cvar`. Related: `landscape_import_heightmap`, `landscape_export_heightmap`, `carve_under_actor`
- Source: RN; local cvar definitions
- Gotcha: Blueprint brushes (Landmass, Water) still force the old global merge.

### 15. Celestial Vault
Sun, moon, planets and stars placed correctly for a date and place.
- Status: Experimental (.uplugin)
- Enabled by: Plugin `CelestialVault` (uses `DaySequence`), not on by default
- Entry points: `ACelestialVaultDaySequenceActor` (`GetSunInfo`, `GetMoonInfo`, `RebuildAll`; `Year`, `Month`, `Day`, `Latitude`, `Longitude`)
- Coverage: **PYTHON**. `unreal.CelestialVaultDaySequenceActor` by `run_python`
- Source: RN; plugin headers
- Gotcha: `spawn_sky` builds a different, simpler sky. Do not use both: two suns.

## PCG (plugin `PCG`, flagged beta, off by default)

### 16. PCG on the GPU and new nodes
Scatter far more points on the GPU; new nodes such as Skinned Mesh Spawner, Apply Hierarchy, Generate Grass Maps, Generate Seed.
- Status: Plugin flagged beta
- Enabled by: Plugin `PCG`; GPU is chosen per node
- Entry points: `UPCGGraph`, `UPCGCustomHLSLSettings`, `UPCGSkinnedMeshSpawnerSettings` (in stubs)
- Coverage: **DEDICATED**. `list_pcg_nodes`, `add_pcg_node`, `connect_pcg_nodes`, `set_pcg_node_property`, `execute_pcg_graph`
- Source: RN; Plugins/PCG/Source/PCG/Public/Elements
- Gotcha: Writing Custom HLSL text through our tool is unverified. New maps have the PCG landscape cache disabled, so runtime CPU generation from landscape can fail.

### 17. Multithreaded PCG execution and frame budgets
Graphs run faster and limit their time per frame.
- Status: Label not recorded
- Enabled by: On: `pcg.GraphMultithreading`=true; `pcg.FrameTime`=5, `pcg.EditorFrameTime`=15 (ms)
- Entry points: Also `pcg.RuntimeGeneration.NumGeneratingComponents`=16
- Coverage: **CVAR/PROPERTY**. `set_cvar`
- Source: RN; local cvar definitions

### 18. PCG Biome Core V2
Ready-made system for forests and biomes.
- Status: Experimental (RN)
- Enabled by: Plugins `PCGBiomeCore`, `PCGBiomeSample`, off
- Entry points: Content-based Blueprints and data assets
- Coverage: **PYTHON**. `run_python` plus `spawn_actor`; exact assets and steps unverified
- Source: RN
- Gotcha: Copy the plugins into the project before changing engine version.

## Animation and Sequencer

### 19. Retargeting as a stack of operations
Retargeters are now ordered, configurable steps, with better handling of different proportions.
- Status: Label not recorded
- Enabled by: Plugin `IKRig`, on
- Entry points: `UIKRetargeterController` (`AddRetargetOp`, `AddDefaultOps`, `MoveRetargetOpInStack`, `SetRetargetOpEnabled`, `GetOpController`)
- Coverage: **DEDICATED**. `ikrig_create`, `retarget_setup`, `retarget_align_pose`, `retarget_animations`, `rt_live`. Adding or reordering single steps: `run_python`
- Source: RN; IKRig plugin headers
- Gotcha: Old root/global settings functions still exist; prefer op controllers.

### 20. Tween tools, curve editor and anim layers
Faster in-between posing and key editing.
- Status: Label not recorded
- Enabled by: Control Rig and Sequencer editor
- Entry points: `ControlRigSequencerLibrary`, `USequencerCurveEditorObject` (in stubs)
- Coverage: **DEDICATED**. `pose_tween`, `seq_curve`, `pose_layer`, `pose_space_switch`, `pose_constrain`, `seq_constrain`
- Source: RN
- Gotcha: Lattice and hotkey tools are mouse-only.

### 21. Motion trails rewrite
Draws and edits the path of a control in the viewport.
- Status: Label not recorded
- Enabled by: Control Rig editor
- Entry points: Viewport overlay
- Coverage: **DEDICATED**. `pose_trail` samples the path and gives an equivalent; Epic's editable overlay itself is UI-only
- Source: RN
- Gotcha: The overlay is not seen in our captures.

### 22. Sequencer Navigation Tool and proxy bindings
Find, colour and organise items across nested sequences; spawned items can be shared between bindings.
- Status: Navigator plugins flagged experimental
- Enabled by: `SequenceNavigator`, `LevelSequenceNavigatorBridge`, on
- Entry points: No scripted classes found; proxy picker is in the binding details panel
- Coverage: **UI-ONLY/C++-ONLY**. Alternatives: `seq_subsequence`, `seq_master`, `seq_tracks`
- Source: RN; Plugins/Experimental/SequenceNavigator
- Gotcha: Mute/Solo is now editor-only state; Deactivate is the one that is saved.

### 23. Sequencer Anim Mixer and stitch track
Blend clips in one mixer; fill gaps by motion matching.
- Status: Experimental (RN)
- Enabled by: Plugins `MovieSceneAnimMixer`, `MovieScenePoseSearchTracks`, off
- Entry points: `UMovieSceneStitchAnimTrack`, `UMovieSceneStitchAnimSection`
- Coverage: **PYTHON**. Add track and section by `run_python` (unverified). Alternative: `anim_stitch`
- Source: RN; plugin headers
- Gotcha: Stitching works only with the new Unreal Animation Framework.

### 24. Relative time scaling from localised audio
Shots stretch to fit longer or shorter dubbed dialogue.
- Status: Experimental (RN)
- Enabled by: Core Sequencer
- Entry points: `UMovieSceneScalingAnchors` (hidden class, properties not exposed, not in stubs)
- Coverage: **UI-ONLY/C++-ONLY**. Closest: time warp through `run_python` (`MovieSceneTimeWarpExtensions`)
- Source: RN; Source/Runtime/MovieScene/Public/Decorations/MovieSceneScalingAnchors.h

### 25. Gameplay Cameras rigs in Sequencer
Reusable camera behaviour rigs, usable like camera prefabs.
- Status: Experimental (RN)
- Enabled by: Plugin `GameplayCameras`, on
- Entry points: `AGameplayCameraRigActor`, `UCameraRigAsset`, `UGameplayCameraComponentBase`
- Coverage: **PYTHON**. Place and key by `run_python`; the rig graph is made in its editor. Alternative: `shot_camera`, `shot_camera_follow`, `shot_rig`
- Source: RN; plugin headers

### 26. Control Rig Physics
Secondary motion simulated inside a rig.
- Status: Experimental (RN)
- Enabled by: Plugin `PhysicsControl`, not on by default
- Entry points: `FRigPhysicsBodyComponent`, `FRigPhysicsJointComponent`, `FRigPhysicsSolverComponent`
- Coverage: **PYTHON**. Through `RigVMController` node creation, as our rig builder does for other nodes; the physics path is unverified and `cr_build` has none
- Source: RN; Plugins/Experimental/PhysicsControl/Source/ControlRigPhysics

### 27. Locomotor
Procedural walking for characters with any number of legs.
- Status: Experimental (RN)
- Enabled by: Plugin `Locomotor`, not on by default
- Entry points: `FRigUnit_Locomotor` Control Rig node
- Coverage: **PYTHON**. `RigVMController` (unverified). Alternative: `anim_walk`
- Source: RN; plugin headers

### 28. Sculpt morph targets in editor
Make corrective or facial shapes without another program.
- Status: Plugin flagged experimental
- Enabled by: `SkeletalMeshMorphTargetEditingTools`; scripted route needs `GeometryScripting`
- Entry points: `CopyMorphTargetToSkeletalMesh` (BlueprintCallable)
- Coverage: **PYTHON**. `unreal.GeometryScript_AssetUtils`; the sculpt brush is UI-only
- Source: RN; Plugins/Runtime/GeometryScripting/Source/GeometryScriptingCore/Public/GeometryScript/MeshAssetFunctions.h

### 29. Bake sequence characters to Geometry Cache
Turns animated characters into a frame-by-frame mesh.
- Status: Plugin flagged experimental
- Enabled by: `GeometryCacheLevelSequenceBaker`, not on by default
- Entry points: Private options object only
- Coverage: **UI-ONLY/C++-ONLY**. None
- Source: RN; Plugins/Experimental/GeometryCacheLevelSequenceBaker

## MetaHuman

### 30. MetaHuman Creator inside the editor
Create, sculpt, dress and assemble MetaHumans in Unreal, bodies included.
- Status: Plugin flagged beta
- Enabled by: Plugin `MetaHumanCharacter`, off; Win64; 5.8 GB content, installed here
- Entry points: `UMetaHumanCharacter` properties; `UMetaHumanCharacterEditorSubsystem` has no exposed functions
- Coverage: **UI-ONLY/C++-ONLY**. Create, edit, rig and assemble are C++ only (`UMetaHumanCharacterInstance.Assemble` is callable but limited). After assembly: `pose_setup_character` and the groom binding tools
- Source: RN, FORUM; plugin headers
- Gotcha: Changing raw properties probably does not update the character (inference). Driving it needs C++ in our plugin.

### 31. MetaHuman Animator: face animation from audio, video or depth
Turns a voice recording or face video into facial animation.
- Status: Label not recorded
- Enabled by: Plugin `MetaHuman` (shown as MetaHuman Animator), not on by default
- Entry points: `UMetaHumanPerformance` (`SetBlockingProcessing`, `StartPipeline`, `CanExportAnimation`, `ExportAnimation`), `UMetaHumanPerformanceExportUtils`
- Coverage: **PYTHON**. `run_python`; Epic ships samples `process_audio_performance.py`, `process_performance.py`, `export_performance.py`
- Source: RN; Plugins/MetaHuman/MetaHumanAnimator/Content/Python
- Gotcha: Depth solving needs a separate depth-processing plugin that was NOT found in this install. Audio needs the least input.

### 32. MetaHuman Live Link (webcam or microphone)
Real-time face animation from an ordinary camera or audio.
- Status: Label not recorded
- Enabled by: Plugin `MetaHumanLiveLink`, not on by default
- Entry points: `ULiveLinkPreset` (`ApplyToClient`, `BuildFromClient`), `ULiveLinkBlueprintLibrary` (in stubs)
- Coverage: **PYTHON**. Create the source once in the UI, save a preset, then apply it by `run_python`. No callable source creation was found
- Source: RN; plugin headers

## Virtual production and capture

### 33. Take Recorder subsystem
Script control of recording: slate, take number, sources, frame rate.
- Status: Label not recorded
- Enabled by: Plugin `Takes`, not on by default
- Entry points: `UTakeRecorderSubsystem` (`AddSourceForActor`, `SetSlateName`, `SetTakeNumber`, `StartRecording`, `StopRecording`; in stubs)
- Coverage: **DEDICATED**. `take_record` records level actors. Slate, take number and Live Link sources: `run_python` with `unreal.get_engine_subsystem(unreal.TakeRecorderSubsystem)`
- Source: RN; plugin headers
- Gotcha: It is an ENGINE subsystem. Live Link sources now use engine timecode by default, not the source's own.

### 34. Mocap Manager
Panel for performers, props and takes on a capture day.
- Status: Experimental (FORUM)
- Enabled by: Plugins `PerformanceCaptureWorkflow`, `PerformanceCaptureCore`, not on by default
- Entry points: `UPCapSessionTemplate`, `UPerformanceCaptureSubsystem`, `UPCapPropComponent`
- Coverage: **PYTHON**. Data assets and components by `run_python`; daily operation is the panel
- Source: RN, FORUM; plugin headers

### 35. Cinematic Assembly Tools
Production templates: shot schemas, naming, metadata.
- Status: Experimental (RN)
- Enabled by: Plugin `CinematicAssemblyTools`, not on by default
- Entry points: `UCineAssembly` (`SetLevel`, `SetNoteText`, `SetMetadataAsString`, `SetParentAssembly`), `UCineAssemblySchema`
- Coverage: **PYTHON**. `run_python`; a "create from schema" call was not found. Alternative: `seq_master`
- Source: RN; plugin headers
- Gotcha: Related: Naming Tokens, experimental (`UNamingTokensEngineSubsystem.EvaluateTokenString`).

### 36. nDisplay failover and DLSS
LED clusters can survive losing a machine, including the primary; DLSS upscaling support.
- Status: Label not recorded
- Enabled by: Plugin `nDisplay`, off
- Entry points: `FDisplayClusterConfigurationFailoverSettings`, `FDisplayClusterConfigurationUpscalerSettings` (in stubs)
- Coverage: **CVAR/PROPERTY**. Edit the nDisplay config by `run_python`
- Source: RN; Plugins/Runtime/nDisplay/Source/DisplayClusterConfiguration/Public/DisplayClusterConfigurationTypes.h
- Gotcha: Not relevant to a wall driven by disguise RenderStream. DLSS needs NVIDIA's own plugin.

## Motion design

### 37. Cloners and Effectors
Arrays of objects animated by fields: suited to LED graphics.
- Status: Plugin flagged beta
- Enabled by: `ClonerEffector`, not on by default (Motion Design itself = `Avalanche`, beta, off)
- Entry points: `ACEClonerActor`, `UCEClonerComponent` (`SetLayoutName`, `SetSeed`, `ConvertToInstancedStaticMeshes`), `UCEClonerLibrary`, `UCEEffectorComponent`
- Coverage: **PYTHON**. `unreal.CEClonerComponent` (in stubs)
- Source: RN; Plugins/VirtualProduction/ClonerEffector
- Gotcha: Cloners are Niagara components underneath.

### 38. Photoshop layer import
PSD layers become separate planes in the level.
- Status: Experimental (.uplugin)
- Enabled by: Plugin `PSDImporter`, not on by default
- Entry points: `UPSDDocument` (`GetLayers`), `APSDQuadActor`, `APSDQuadMeshActor`
- Coverage: **PYTHON**. `run_python`; scripted import through asset tools is unverified
- Source: RN; Plugins/Experimental/PSDImporter

## Media and rendering out

### 39. Electra Protron player and Media Plate holdout
Optimised local video playback; plates can be composited separately from the scene.
- Status: Media Plate plugin flagged beta
- Enabled by: `ElectraPlayer` off; `MediaPlate` on; `AppleProResDecoderElectra`, `HAPDecoderElectra` off
- Entry points: `AMediaPlate.bEnableHoldoutComposite`, `UMediaPlateComponent` (`Open`, `Play`, `Seek`, `SelectExternalMedia`, `bLoop`; in stubs)
- Coverage: **PYTHON**. `unreal.MediaPlateComponent`
- Source: RN; plugin headers
- Gotcha: The .uplugin limits Protron to local mp4 files on desktop. Frame sync with RenderStream is untested.

### 40. NDI input
Receive network video.
- Status: Experimental (.uplugin)
- Enabled by: Plugin `NDIMedia`, off
- Entry points: `UNDIMediaSource`, `UNDIMediaOutput`, `UNDIMediaSourceFactory`
- Coverage: **PYTHON**. `run_python` with the factory
- Source: RN; Plugins/Media/NDIMedia
- Gotcha: NDI runtime requirements not checked.

### 41. Quick Render
One-click render of the current view or sequence.
- Status: Beta (FORUM)
- Enabled by: Plugin `MovieRenderPipeline`, off
- Entry points: `UMovieGraphQuickRenderSubsystem` (`BeginQuickRender`), `UMovieGraphQuickRenderModeSettings` (in stubs)
- Coverage: **PYTHON**. `run_python`; Epic sample `MovieGraphQuickRenderExample.py`. Similar tools: `shot_render`, `shot_stills`
- Source: RN, FORUM; Plugins/MovieScene/MovieRenderPipeline/Content/Python

### 42. Movie Render Graph: tiling and 360 panoramas
Very large frames and 360 images from the graph renderer.
- Status: RN calls tiling initial support
- Enabled by: Plugin `MovieRenderPipeline`, off
- Entry points: `UMovieGraphDeferredRenderPassNode` (`bEnableHighResolutionTiling`, `TileCount`, `OverlapPercentage`, `bAllocateHistoryPerTile`, `bPageToSystemMemory`), `UMovieGraphDeferredPanoramicNode` (in stubs)
- Coverage: **PYTHON**. `run_python` on the graph; `shot_render_graph` has neither
- Source: RN; plugin headers
- Gotcha: Lumen and TSR need history per tile, which uses much GPU memory; paging to system memory is about 3x slower (RN). Tiling also covers the path tracer.

### 43. Movie Render Graph: MP4, ProRes, multipart EXR
Finished video straight from the renderer.
- Status: MP4 experimental (RN)
- Enabled by: Plugin `MovieRenderPipeline`; ProRes needs `AppleProResMedia` (off)
- Entry points: `UMovieGraphMP4EncoderNode`, `UMovieGraphAppleProResNode`, `UMovieGraphImageSequenceOutputNode_MultiLayerEXR.bMultipart`, `UMovieGraphWarmUpSettingNode` (in stubs)
- Coverage: **PYTHON**. `run_python`; `shot_render` makes its MP4 from PNG frames instead
- Source: RN; plugin headers
- Gotcha: Alpha output is now switched on automatically during renders (`MoviePipeline.AlphaOutputOverride` 0 disables it).

## Assets, simulation and audio

### 44. Interchange import (FBX, glTF, USD)
The newer import system, scriptable and extendable.
- Status: USD route experimental (RN)
- Enabled by: `Interchange` plugins; `InterchangeOpenUSD` off
- Entry points: `UInterchangeManager` (`ImportAsset`, `ImportScene`, `ReimportAsset`), `UInterchangeGenericMeshPipeline` (in stubs), `UInterchangeUsdPipeline`
- Coverage: **PYTHON**. `unreal.InterchangeManager`. `anim_fbx`, `skel_fbx`, `seq_fbx` cover characters, animation and sequences only
- Source: RN; Interchange plugin headers
- Gotcha: RN says FBX-to-level uses Interchange by default, but the local code default of `Interchange.FeatureFlags.Import.FBX.ToLevel` is false and no override was found in engine Config.

### 45. Geometry Script additions
More scripted mesh editing: simplify, transfer vertex colours and UVs, sort, sculpt layers.
- Status: Label not recorded
- Enabled by: Plugin `GeometryScripting`, not on by default
- Entry points: `ApplyEditorSimplifyToTriangleCount`, `TransferVertexColorsFromMesh`, `TransferMeshUVsByProjection`, `MergeSculptLayers`, `ApplyMeshIsoCurves`
- Coverage: **PYTHON**. `unreal.GeometryScript_*` libraries by `run_python`
- Source: RN; GeometryScripting headers

### 46. Texture Graph
Node-based texture making inside Unreal.
- Status: Beta (RN)
- Enabled by: Plugin `TextureGraph`, off
- Entry points: `UTG_BlueprintFunctionLibrary` (`SetScalarParameterValue`, `RenderTextureGraph`, `ExportTextureGraph`)
- Coverage: **PYTHON**. Set parameters of an existing graph and export; building nodes by script is unverified
- Source: RN; Plugins/TextureGraph
- Gotcha: Epic misspelt the script name of the library: `TextureScreptingLibrary`.

### 47. Dataflow cloth, outfits and destruction
Node-based setup for clothing, resizable outfits and destruction.
- Status: Mixed: cloth plugins flagged beta, outfit and Dataflow experimental
- Enabled by: `Dataflow` on; `ChaosOutfitAsset` off
- Entry points: `UDataflowBlueprintLibrary` (`RegenerateAssetFromDataflow`, `EvaluateTerminalNodeByName`, variable overrides; in stubs)
- Coverage: **PYTHON**. Regenerate and change variables by `run_python`; authoring the graph is UI
- Source: RN; Source/Runtime/Experimental/Dataflow/Engine/Public/Dataflow/DataflowBlueprintLibrary.h

### 48. Audio scrubbing in Sequencer
Hear clear sound while dragging the playhead.
- Status: Label not recorded
- Enabled by: On: `Sequencer.Audio.EnableGranularScrubbing`=true
- Entry points: `Sequencer.Audio.ScrubWidthMilliseconds`, `Sequencer.Audio.EnableGranularScrubbingWhileStationary`
- Coverage: **CVAR/PROPERTY**. `set_cvar`; the clips themselves: `seq_audio`
- Source: RN; local cvar definitions

### 49. MetaSound updates
Configurable nodes and new channel-agnostic types.
- Status: Channel-agnostic types experimental (RN)
- Enabled by: MetaSound plugin
- Entry points: MetaSound graph assets
- Coverage: **DEDICATED**. `metasound_nodes`, `metasound_build`, `metasound_read`, `sound_render`
- Source: RN
- Gotcha: Support for the new node configuration data in our tools is unverified.

## Other 5.6 items, in brief (not counted)

- Gameplay AI: Mass builder and processor changes are C++ (our `riot_*` tools sit on Mass); no StateTree authoring library was found; Mover, Iris and Instanced Actors plugins are experimental.
- Standalone HLODs for sub-worlds: `bHasStandaloneHLOD` on the World Partition object, then an HLOD build.
- Mutable (beta, off): `UCustomizableObjectInstance` parameters are scriptable; old clothing behaviour needs the `MutableClothing` plugin.
- Virtual Camera can record as a CineCamera. Live Link OpenTrackIO (beta, off): first source setup is UI.
- Capture Manager (FORUM: experimental) runs in the separate Live Link Hub app, outside our editor server.
- DMX pixel mapping actors can be placed in levels and started or stopped from Blueprint.
- Motion Design Data Link and Scene State: experimental, graph authoring mostly UI. Material Designer (`DynamicMaterial`, beta): partly scriptable.
- New subtitles plugin (experimental, off); Audio Insights and Media Viewer (UI).
- Editor: redesigned Content Browser and viewport toolbar, Project Launcher, incremental cook (experimental), Zen streaming (beta). `CollectionManagerSubsystem` makes collections scriptable.

## Deprecated, removed or changed

- `MovieSceneSequenceExtensions` `AddSpawnableFromInstance` / `AddSpawnableFromClass`: use the same functions on `LevelSequenceEditorSubsystem` (the header marks the old ones deprecated since 5.5). The calls found in our `Tools/python` files already use the subsystem.
- Python: names spelt `lo_ds` are now `lods`. Asset Tags Subsystem collection functions moved to the Collection Manager subsystem.
- The old hardware ray traced translucency is now "legacy" and deprecated; distance fields on dynamic mesh components are deprecated (use hardware ray traced Lumen).
- Landscape: per-proxy heightmap compression replaced by `landscape.HeightmapCompressionMode`; separate Build Grass Maps, Physical Materials and Nanite commands removed.
- PCG C++: `UPCGPointData` code should move to `UPCGBasePointData`.
- Virtual Scouting 1.0 tools; `Editor.ReflectEditorLevelVisibilityWithGame` support for ICVFX; Remote Control active masks; TraceDataFilters plugin; ML Deformer Nearest Neighbor model (use Detail Pose).
- `MassEntity` and `StructUtils` plugins are marked deprecated from 5.5 (now part of the engine).
- Blueprints may now compile during Play; the setting became a disallow list.
- Platforms: Quest 1, ARCore OpenGL, Linux toolchains older than v23.

## Top gaps: where a dedicated tool would help this team

1. **Voice or video to MetaHuman face animation.** `UMetaHumanPerformance` is scriptable and Epic ships sample scripts; no tool of ours uses it. Start with audio only.
2. **Delivery options in `shot_render_graph`.** Add high-resolution tiling, 360 panorama, ProRes/MP4, multipart EXR and warm-up. Useful for LED plates and 360 backdrops.
3. **Video playback setup and check.** Place a Media Plate, choose player and codec, loop, set holdout, add it to a sequence, and report whether it really plays.
4. **Instanced skinned crowds.** Build an animation bank, place instances, measure frame time against the VAT crowd. Prototype first: maturity is unverified.
5. **Live Link and Take Recorder session.** Apply presets, list subjects and their state, set slate and take, record Live Link sources.

Next: general FBX/glTF/USD/texture import through Interchange; GPU pass breakdown from ProfileGPU; Cloner/Effector builder for LED graphics; Petzval values in `shot_look` (small). MetaHuman Creator control is a real gap but needs C++ in our plugin.

## Not verified

- No behaviour, performance or image quality was tested.
- Official blog not read (403); detailed release notes not read in full.
- Maturity of instanced skinned meshes, and of every "Label not recorded" entry.
- MetaHuman Creator/Animator, Cinematic Assembly, Mocap Manager, Celestial Vault, PSD, NDI, Texture Graph and stitch track classes: headers only. They are absent from the two Python stub files checked, probably because those projects do not enable the plugins.
- Scripted creation of: Fast Geometry transformer entry, stitch track, physics and Locomotor rig nodes, cine assembly from schema, PSD import, PCG Custom HLSL text, biome setup.
- Whether FBX-to-level really uses Interchange by default in 5.6.1.
- How any media or motion design feature behaves through disguise RenderStream.
