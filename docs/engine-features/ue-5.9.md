# Unreal Engine 5.9: features and whether our MCP server can drive them

Researched 2026-12-10. Read-only: no editor was launched or contacted. **Nothing here was tested.** "Reachable" means the class, function or setting was found in the local 5.9 headers, plugin files or DLL strings. Items marked (unverified) still need checking.

## How to read it

- Local paths are relative to `<UE install>\UE_5.9\Engine`. `P/` = its `Plugins` folder.
- Coverage labels (one primary label each, so the counts add up):
  - **DEDICATED**: one of our own tools does it.
  - **PYTHON**: no dedicated tool, but `run_python` can reach a reflected class or function.
  - **EPIC-MCP**: best route is an Epic toolset, via our `epic_toolsets` / `epic_describe` / `epic_call`.
  - **CVAR/PROPERTY**: console variable or plain property (`set_cvar`, `set_actor_property`, project ini).
  - **UI/C++-ONLY**: needs a person at the UI, a command line outside the editor, or C++.
  - **UNKNOWN**: route not established.
- cvar names come from DLL strings (the installed engine has no .cpp files). Defaults come from neighbouring help text: confirm with `get_cvar`.
- Python names are the snake_case form of the C++ names. Confirm with `discover_python_class`.

## Is the local build the release?

**No, it is a Preview build.** Local 5.9 is CL 60738873 (branch ++UE5+Release-5.9), files dated 2026-11-20. 5.9 was released 2026-12-10 [S2, S5]. "Preview 2" specifically is an inference. No source gave the release changelist number.

In the release notes or video, but **not found locally**:

| Item | Local state |
|---|---|
| Python 3.13.17 [S1] | ships `python311.dll` |
| `MutableAgentSkills` plugin | absent |
| `r.TSR.PrefilteredAlpha` | absent |
| A plugin named "GaiA" | absent under that name; `AnimGenOffline` + `Kimodo` appear to be it (inference) |
| Removal of `MutablePopulation` | plugin is still present locally |
| Radial marking menus (video) | nothing found except VREditor's old radial menu |
| Markerless mocap plugin | separate Fab download; not installed in local 5.9 |

Recheck all "missing" items after installing the release.

## Summary table

| # | Feature | Status | Coverage |
|---|---|---|---|
| 1 | Unreal Assistant with external agents | Experimental | UI/C++-ONLY |
| 2 | Unreal MCP and toolsets | Experimental | DEDICATED |
| 3 | Expanded and async Python | Experimental | DEDICATED |
| 4 | Unreal Canvas | Experimental | UI/C++-ONLY |
| 5 | GaiA / Kimodo animation generation | Experimental | PYTHON |
| 6 | Radial marking menus | Unknown | UI/C++-ONLY |
| 7 | Time Posing | Not stated | PYTHON |
| 8 | Motion trail scripting, Edit Pivot | Not stated | PYTHON |
| 9 | New tween sliders | Not stated | PYTHON |
| 10 | Anim layers, selection sets, pose blending | Not stated | PYTHON |
| 11 | Quads on skeletal meshes | Not stated | PYTHON |
| 12 | Web platform | Experimental | UI/C++-ONLY |
| 13 | Native Gaussian Splats | Experimental | PYTHON |
| 14 | Dynamic Wind | Experimental | PYTHON |
| 15 | Faster Nanite culling | Not stated | CVAR/PROPERTY |
| 16 | Lore version control | Experimental | UNKNOWN |
| 17 | High-volume DebugDraw | Experimental | UI/C++-ONLY |
| 18 | Viewport Annotation (Doodle) | Experimental | PYTHON |
| 19 | Lumen World Cache | Experimental | CVAR/PROPERTY |
| 20 | AVBOIT transparency | Not stated | CVAR/PROPERTY |
| 21 | Ambient Lighting Volumes | Experimental | PYTHON |
| 22 | Virtual and cascaded shadow changes | Not stated | CVAR/PROPERTY |
| 23 | MegaLights changes | Not stated | CVAR/PROPERTY |
| 24 | TSR alpha | Not stated | CVAR/PROPERTY |
| 25 | nDisplay in Movie Render Graph | Beta | PYTHON |
| 26 | Movie Render Graph outputs, Quick Render | Not stated | PYTHON |
| 27 | New Composure | Beta | PYTHON |
| 28 | Media I/O | Not stated | PYTHON |
| 29 | MetaHuman Animator by agents | Not stated | EPIC-MCP |
| 30 | Markerless mocap | Beta | UNKNOWN |
| 31 | MetaHuman Creator, Collection, Crowd scripting | Crowd: Experimental | PYTHON |
| 32 | Mass animation and Mass Characters | Experimental | CVAR/PROPERTY |
| 33 | PCG additions | Not stated | DEDICATED |
| 34 | Landscape edit-layer API | Experimental | PYTHON |
| 35 | Procedural Vegetation Editor | Experimental | PYTHON |
| 36 | Mesh Partition / Mesh Terrain | Experimental | PYTHON |
| 37 | Unreal Animation Framework (UAF) | Experimental | EPIC-MCP |
| 38 | New IK Retargeter ops | Experimental | PYTHON |
| 39 | Sequencer scripting and validator | Not stated | DEDICATED |
| 40 | Performance toolset, Insights MCP | Experimental | DEDICATED |
| 41 | Fab Agent API | Experimental | EPIC-MCP |
| 42 | UI: Common UI, UMG view models | Beta / Experimental | EPIC-MCP |

"Not stated" means no maturity label was seen in the sources as read, not that the feature is production-ready.

## A. AI and agent features

### 1. Unreal Assistant with external agents
- **What:** chat panel in the editor (formerly Epic Developer Assistant) that can run Claude Code, Codex, Cursor, OpenCode or a custom agent.
- **Enable:** `P/Experimental/AIAssistant`, on by default. External-agent mode is off (`bUseExternalAgent = false`), in Editor Preferences.
- **Classes:** `UAIAssistantContextUser` (`DefaultToolAccessPreference`, `bUseExternalAgent`, `ExternalAgent`, `CustomAgentCommand`, `CustomAgentArguments`).
- **Coverage:** UI/C++-ONLY. It is a panel for people. The access level is a safety setting: agents must not change it themselves.
- **Gotchas:** Claude Code needs the npm package `@agentclientprotocol/claude-agent-acp`; Codex needs `@agentclientprotocol/codex-acp`. Restart the editor afterwards. Do not put credentials in the custom command fields: the header says the editor logs them.
- **Sources:** S1, S2, S3; `P/Experimental/AIAssistant/Source/AIAssistantEditor/Private/AIAssistantToolset.h`.

### 2. Unreal MCP and toolsets
- **What:** Epic's own MCP server. It now starts with the editor and keeps sessions across restarts [S2]. Adds progress streaming.
- **Enable:** `P/Experimental/ModelContextProtocol` and AllToolsets, on by default locally. Auto-start is on in `Config/BaseEditorPerProjectUserSettings.ini` (the C++ default is off). Port 8000.
- **Classes:** `UModelContextProtocolSettings` (`ServerPortNumber`, `ServerUrlPath`, `bAutoStartServer`, `bEnableToolSearch`, `AdditionalAllowedOrigins`).
- **Coverage:** DEDICATED: `epic_toolsets`, `epic_describe`, `epic_call`.
- **Gotchas:** AllMetaHumanToolsets, GeometryToolset, CaptureManagerToolset and KnowledgeBaseToolset are not in the AllToolsets list; enable them separately. Two editors would want the same port 8000. Our bridge should cope with the new streaming (read from its code, not tested).
- **Sources:** S1, S2, S4.

### 3. Expanded and async Python
- **What:** more editor systems scriptable (audio, MetaSound, modelling, physics, Niagara, materials, PCG, networking, UI, Sequencer, animation), plus async calls.
- **Enable:** `P/Experimental/PythonScriptPlugin`. Async helpers are in `Content/Python/_editor_asyncio`.
- **Examples in headers:** `UDataflowScriptingSubsystem` (47 functions), MetaSound, Niagara and physics-asset toolsets.
- **Coverage:** DEDICATED: `run_python`, with `discover_python_class` and `discover_python_search`. MetaSound and Niagara also have our own tools.
- **Gotchas:** the release uses Python 3.13, so compiled packages built for 3.11 must be reinstalled. Whether `run_python` accepts top-level `await` is unverified. Networking APIs were not checked.
- **Sources:** S1, S2.

### 4. Unreal Canvas
- **What:** a board for generating images, concept art and 3D meshes, linked to the level.
- **Enable:** `P/Developer/UnrealCanvas/` (UnrealCanvasGraph, UnrealCanvasBridge, UnrealCanvasAnnotations; default state not declared). Separate app: `Binaries/Win64/UnrealCanvasApp.exe`.
- **Classes:** `UUnrealCanvasBridgeSettings`, `AUnrealCanvasCutoutActor` (`SetActiveVariant`), `UUnrealCanvasSpatialAnnotationEditorSubsystem` (`PlaceAnnotation`, `AnnotateActor`, `GetAnnotations`).
- **Coverage:** UI/C++-ONLY for generation (no reflected generate function found). Annotations are reachable by PYTHON and by Epic's `UUnrealCanvasSpatialAnnotationToolset`.
- **Gotchas:** needs your own provider API keys or command-line agents; the user pays, and enters the keys.
- **Sources:** S1, S2, S3.

### 5. GaiA / Kimodo animation generation
- **What:** generates character animation in Sequencer from a text prompt and a path. NVIDIA **Kimodo** is the first generator ("Komodo" is a mis-hearing).
- **Enable:** locally `P/Experimental/Animation/AnimGenOffline` (off) and `P/Experimental/Animation/Kimodo` (default state not declared).
- **Entry points:** `UAnimGenOfflineMixerExtensions.AddGeneratedAnimationSectionAsync`; `UAnimGenOfflineGeneratorSection` (`PoseGenerator`, `TrajectoryGenerator`, `Retargeter`, `OutputAsset`); `UKimodoPoseGenerator` (`RandomSeed`, `NumVariations`, `QualityMode`, `AnimDescriptionOverride`); `UKimodoSettings`.
- **Coverage:** PYTHON for setting up the section. **No reflected function to start generation was found**: a person presses Generate, or perhaps `ui_click` (unverified).
- **Gotchas:** installs Python ML packages and downloads model weights from Hugging Face. Needs a Hugging Face token with access to the gated Llama 3 8B Instruct model; the user must enter it. NVIDIA's README says about 17 GB VRAM; Epic's default 4-bit text encoder should lower that. Code is Apache-2.0, SOMA weights use NVIDIA's open model licence, and **SMPL-X weights are R&D only**: check which model is used before client work.
- **Sources:** S1, S2; plugin files.

## B. Animation tools

### 6. Radial marking menus
- **What:** pop-up radial menus for animators, per the video. Not found in the release notes, forum post or local files.
- **Coverage:** UI/C++-ONLY. Agents do not need it: call the underlying functions instead (items 7-10).

### 7. Time Posing
- **What:** moves a pose across a range of dense keys with falloff, for mocap clean-up.
- **Enable:** `P/Editor/SequencerAnimTools`, on by default.
- **Entry points:** `USequencerAnimToolsEditorLibrary`: `SetTimePosingActive`, `SetTimePosingRange`, `FrameTimePosingRangeOnSelectedKeys`, `GetTimePosingWeight`, `TimePoseActorWorldTransform`, `TimePoseControlRigWorldTransform`, `SetTimePosingSettings`.
- **Coverage:** PYTHON; also exposed to Epic's MCP.
- **Gotchas:** the state belongs to the open Sequencer and is lost when it closes. The range must satisfy far left < middle left <= middle right < far right.
- **Sources:** S6; `P/Experimental/Toolsets/AnimationAssistantToolset/Content/Python/animation_toolset/skills/sequencer_anim_tools.py`.

### 8. Motion trail scripting and Edit Pivot
- **What:** control motion trails by script, and transform several objects about a temporary pivot.
- **Entry points:** same plugin and library as item 7: `PinControlRigMotionTrail`, `SetMotionTrailSettings`, `TransformActorsAboutPivot`, `SetEditPivotToolActive`.
- **Coverage:** PYTHON. Our `pose_trail` already gives its own trail.

### 9. New tween sliders
- **What:** many more ways to blend selected keys.
- **Entry points:** `UControlRigSequencerEditorLibrary`: `TweenControlRig`, `BlendValuesOnSelected` with `EAnimToolBlendOperation` (Tween, BlendToNeighbor, PushPull, BlendRelative, BlendToEase, SmoothRough, ScaleFromNeighborLeft/Right, EasyEase, BlendToTrajectory, TimeOffset, BlendToNoise, BlendToWave, BlendToBuffer, BlendToMirror).
- **Coverage:** PYTHON. Our `pose_tween` covers only the basic tween.
- **Gotchas:** needs Animation Mode. Time offset, noise and wave need keys selected in the Curve Editor.
- **Sources:** S1 (tween fixes), S6; ControlRig headers.

### 10. Anim layers, selection sets and pose blending
- **What:** script Control Rig layers, saved control selections and partial pose application.
- **Entry points:** same library as item 9: `AddAnimLayerFromSelection`, `MergeAnimLayersWithSettings`, `AdjustmentBlendAnimLayer`, `CreateSelectionSetFromSelection`, `ExportSelectionSetsToJson`, `BlendControlRigPoseAsset`.
- **Coverage:** PYTHON. `pose_layer` and `pose_library_save` / `pose_library_apply` cover part. Which of these are new in 5.9 was not checked one by one.

### 11. Quads on skeletal meshes
- **What:** keeps quads on import, selects and paints them in the Skeletal Mesh Editor, exports them to FBX.
- **Enable:** Interchange import option `bRetainPolygons`, off by default.
- **Coverage:** PYTHON on an Interchange import pipeline. Editing is UI only. Our `skel_fbx` imports through `FbxImportUI` and does not set it.
- **Sources:** S1, S2; `P/Interchange/Runtime/Source/Pipelines/Public/InterchangeGenericAssetsPipelineSharedSettings.h`.

### 37. Unreal Animation Framework (UAF)
- **What:** a new node-based animation runtime, with Motion Matching, Choosers, State Tree, montages and MetaHuman face support.
- **Enable:** `P/Experimental/UAF/*`, off. `Sequencer.AnimMixer.UseAnimOps` is off.
- **Coverage:** EPIC-MCP, partial (SequencerAnimMixer toolset). Graph authoring by agents: unknown.
- **Advice:** stay on Anim Blueprints for shows.
- **Source:** S1.

### 38. New IK Retargeter ops
- **What:** Proximity IK, Pelvis Volume and Limb Twist, for better results between different body shapes.
- **Enable:** `P/Experimental/Animation/RelativeIKOp` ("Spatially Aware Retarget Ops"), marked experimental.
- **Entry points:** BlueprintCallable `GetSettings` / `SetSettings` for each op.
- **Coverage:** PYTHON. Adding the op to a retargeter by script was not traced (unverified).
- **Sources:** S1; plugin headers.

### 39. Sequencer scripting and validator
- **What:** wide script access to sequences, plus rule-based checks. Marks also gain ranges [S6].
- **Entry points:** `ULevelSequenceEditorSubsystem`, `UMovieSceneSequenceExtensions`, `USequenceValidatorSubsystem` (`GetValidationRules`, `ValidateSequence`).
- **Coverage:** DEDICATED: `validate_sequence` (our own checks) and the `seq_*` tools. Support for mark ranges was not checked.

## C. Gaussian splats

### 13. Native Gaussian Splats
- **What:** built-in import and rendering of captured splat scenes, with culling and automatic detail levels.
- **Enable:** `P/GaussianSplat/GaussianSplat.uplugin`, **off by default**.
- **Classes:** `UGaussianSplat` (asset: `MinLOD`, `MaxSHDegree`, `bUseQuantizedFormat`), `AGaussianSplatActor`, `UGaussianSplatComponent` (`Asset`, `PointScaleFactor`, `OpacityScale`, `bInvertToneCurve`, `InverseToneCurveStrength`), `UGaussianSplatFactory` + `UGaussianSplatImportOptions` (`CoordinateSpace`, `ImportScale` 100, `SHMaxDegree`). Niagara: splat reader/writer data interfaces and `UNiagaraSplatRendererProperties`.
- **cvars:** `r.GaussianSplat`, `.Depth` (0 = off), `.Velocity` (0; needs depth), `.LOD`, `.ErrorThreshold`, `.DownsampleFactor`, `.SortQuality`, `.NumSplats`.
- **Coverage:** PYTHON (`AssetImportTask`, then spawn and set `Asset`) plus cvars. No tool of ours and no Epic splat toolset found.
- **Gotchas:**
  - Setting import options from Python is unverified: the factory's options property has no edit flag. Defaults should apply.
  - Large files were reported to crash on import; lowering SH Max Degree to 1 helped [S7].
  - Tone-curve inversion targets UE's filmic curve, not ACES 2.0. Check colour on the LED wall.
- **Sources:** S1, S2, S7, S8; plugin headers.

### Native versus NanoGS

Limits marked (UEFN) come from Epic's UEFN reference [S8]. UE 5.9 probably shares them, but that is an inference.

| | Native 5.9 | NanoGS |
|---|---|---|
| Maturity | Experimental | Beta flag; author calls it a proof of concept [S9] |
| Engine | 5.9 | 5.6 and 5.7; no 5.8 or 5.9 build verified |
| Formats | Binary little-endian PLY; SPZ 2, 3, 4. No ASCII PLY or SPZ 1 (UEFN) | PLY only |
| Size limit | One GPU buffer up to 4 GiB including all LODs: about 101M / 63M / 39M / 25M splats at SH 0 / 1 / 2 / 3 (UEFN) | None stated; advice is to slice big files [S9]. 3M splats (744 MB PLY) has been run |
| Memory | 20 / 32 / 52 / 80 bytes per splat at SH 0 / 1 / 2 / 3; stores about 2x the source count (UEFN) | Optional visible-splat cap `gs.MaxRenderBudget`, default unlimited |
| Detail levels | 64-splat clusters, about 1 pixel error | Nanite-style clusters, screen-space error |
| Lighting | Unlit; no shadows, Lumen, reflections or ray tracing (UEFN) | No shadow casting in its source; relighting not found |
| Depth | Tested against the scene, not written by default. Local cvars can enable writing | Not compared |
| Draw order | After fog and translucency, so **scene fog does not cover splats, and splats draw over glass**. Before DoF, bloom and tone mapping (UEFN) | Not compared |
| Overlapping actors | Sorted per actor, so overlaps can look wrong (UEFN) | Uses a global accumulator and sort [S9]; overlap behaviour not checked |
| Collision | None; add a hidden mesh (UEFN) | Not checked |
| Particles | Niagara can read, write and render splats | Not checked |
| Platforms | ES3.1 and up | SM5 shader gate; our skill says the project needs SM6 |
| nDisplay, RenderStream, stereo | **Not documented. Must be tested** | **Not documented. Must be tested** |
| Licence | Engine EULA | MIT |

**Recommendation:** keep NanoGS for current 5.6 shows. Trial native splats in a throwaway 5.9 project and test on the RenderStream output before any commitment.

**Do not enable both plugins in one project.** Both define `AGaussianSplatActor` and `UGaussianSplatComponent`, confirmed in both plugins' headers, so a name clash is likely (not tried). The asset classes differ, so plan to re-import the PLY.

## D. Rendering and lighting

### 15. Faster Nanite culling
- **What:** automatic speed-up; no content change. Nanite ray tracing is also reported to work across several views [S5], which matters for nDisplay.
- **cvars:** `r.Nanite.Culling.Classification`, `r.Nanite.Culling.AdaptiveFanoutThreadBudget`.
- **Coverage:** CVAR/PROPERTY. Measure before and after with `perf_capture`. **Sources:** S1, S5.

### 17. High-volume DebugDraw
- **What:** draws very large numbers of debug shapes.
- **Enable:** `P/Experimental/DebugDraw`, off. C++ namespace `UE::DebugDraw`, cvars `UE.DebugDraw.*`.
- **Coverage:** UI/C++-ONLY: no Blueprint or Python functions found.

### 19. Lumen World Cache
- **What:** caches lighting in world space, including for skinned, wind-driven and spline meshes.
- **Enable:** opt-in: `r.Lumen.WorldCache.Supported` (probably project ini + restart), `r.Lumen.WorldCache.Allowed`. Needs hardware ray tracing.
- **Coverage:** CVAR/PROPERTY. **Sources:** S3, S6.

### 20. AVBOIT transparency
- **What:** order-independent transparency, so overlapping glass and smoke sort correctly.
- **Enable:** `r.OIT.Method 1` (meaning inferred), `r.AVBOIT.Nanite` (1), `r.AVBOIT.NonNanite` (0).
- **Coverage:** CVAR/PROPERTY. **Source:** S1.

### 21. Ambient Lighting Volumes
- **What:** tints ambient light inside a volume, for a movable Sky Light without Lumen GI.
- **Enable:** project setting `r.SupportAmbientLightingVolumes`, restart.
- **Classes:** `AAmbientLightingVolume`, `UAmbientLightingVolumeComponent` (`SetTint`, `VolumeShape`, `SoftTransitionDistance`, `VolumeSortPriority`).
- **Coverage:** PYTHON, or `spawn_actor` + `set_actor_property`. **Sources:** S3; engine header.

### 22. Virtual and cascaded shadow changes
- **What:** options to reduce shadow cost, and a cascade overlay for debugging.
- **cvars:** `r.Shadow.Virtual.AsyncProjection` (0), `r.Shadow.Virtual.ProjectionResolutionScale`, `r.Shadow.CSMShadowDepthReuse` (0), `r.Shadow.VisualizeCSMOverlay`.
- **Coverage:** CVAR/PROPERTY. **Source:** S1.

### 23. MegaLights changes
- **What:** lights are sorted for about 10-15% faster sampling. Two cvars were renamed (see upgrade notes).
- **Coverage:** CVAR/PROPERTY; check with `get_renderer_state` and `perf_capture`. **Source:** S1.

### 24. TSR alpha
- **What:** better alpha through temporal upscaling. `r.TSR.AlphaChannel` is local; prefiltered alpha is not.
- **Coverage:** CVAR/PROPERTY. Useful for LED alpha renders. **Source:** S1.

## E. Virtual production, output and media

### 18. Viewport Annotation (Doodle)
- **What:** draw notes, arrows and boxes over the viewport.
- **Enable:** `P/Experimental/Doodle`. **Class:** `UDoodleScriptSubsystem` (`OpenLevelEditorOverlay`, `AddArrow`, `AddRectangle`, `GetObjectsUnderPrimitives`).
- **Coverage:** PYTHON; also exposed to Epic's MCP. An agent could read which objects a director circled.

### 25. nDisplay in Movie Render Graph
- **What:** offline renders of LED wall viewports through the graph, with bloom matched across viewports.
- **Enable:** nDisplay plugin, off by default.
- **Classes:** `UDisplayClusterMovieGraphDeferredRenderPassNode` and the PathTracer version (`bIncludeICVFXCameras`, `bIncludeLightCardsAndChromakey`, `bApplyWarpBlend`, `RootActorRef`, `AllowedViewportNamesList`, `StereoMode`, `OverscanMode`, `bIncludeOCIO`).
- **Coverage:** PYTHON. `shot_render_graph` does not add these nodes.
- **Gotchas:** needs an nDisplay root actor. This is offline output, not a replacement for live RenderStream. No header setting for the bloom matching was found.
- **Sources:** S1; plugin headers.

### 26. Movie Render Graph outputs and Quick Render
- **What:** PSD files, 180 degree panoramas, APV/TMV video and one-click renders.
- **Classes:** `UMovieGraphImageSequenceOutputNode_PSD` and `_MultiLayerPSD` (plugin `P/MovieScene/MovieRenderGraphPSD`, off), `UMovieGraphDeferredPanoramicNode.PanoramicMode`, `UMovieGraphApvEncoderNode`, `UMovieGraphTmvEncoderNode`, `UMovieGraphQuickRenderSubsystem` (`BeginQuickRender`, `PlayLastRender`).
- **Coverage:** PYTHON for all of these. `shot_render_graph` writes PNG only (beauty + clean plate); `shot_render` writes MP4.
- **Gotcha:** the notes say PSD is Windows only; the local plugin file also allows Mac and Linux.
- **Sources:** S1, S4.

### 27. New Composure
- **What:** real-time compositing rebuilt around plates and passes.
- **Enable:** `P/Compositing/Composite` and CompositeCore, off.
- **Classes:** `UCompositeEditorLibrary` (`CreateDefaultCompositeActor`, `CreateAndAddCompositeMeshActor`, `GenerateDepthGridMesh`), `ACompositeActor`, `UCompositeLayerPlate`, `UCompositeCleanPlateCaptureSession`. Passes include colour keyer, resample, sharpen, segmentation and render-target extraction.
- **Coverage:** PYTHON.
- **Gotchas:** the segmentation pass ships **no model**: you supply an RF-DETR model in ONNX format, and its DirectML route needs Windows and DirectX 12. The old HoldoutComposite plugin redirects to CompositeCore, so recheck our alpha-render recipe.
- **Sources:** S1; `P/Compositing/Composite/Source/Composite/Public/Passes/CompositePassSegmentation.h`.

### 28. Media I/O
- **What:** shared-memory media between processes, GPUDirect, NDI metadata and tally, APV/TMV codecs, HDR precision control.
- **Enable / classes:** `SharedMemoryMedia` plugin (off: `USharedMemoryMediaOutput`, `USharedMemoryMediaSource`), `UMediaMetadataComponent`, `MediaIO.EnableGPUDirect`, `r.Media.HDR.PrecisionMode`.
- **Coverage:** PYTHON and properties. Epic's `UMediaToolset` can read video info and sample frames.
- **Gotcha:** EXR and HDR changes affect LED plates (see upgrade notes). **Source:** S1.

## F. MetaHumans and crowds

### 29. MetaHuman Animator by agents
- **What:** import footage, process performances from video, depth or audio, and export animation, in batches.
- **Enable:** AllMetaHumanToolsets, off.
- **Toolsets:** `UMetaHumanAnimatorPerformanceTools` (`GenerateAnimationFromFootage`, `GenerateAnimationFromAudio`, `ProcessPerformance`), plus identity, export, depth, calibration and ingest tools (`IngestMonoVideo`, `IngestLiveLinkFace`).
- **Coverage:** EPIC-MCP. **Sources:** S1, S2; `P/Experimental/Toolsets/MetaHumanAnimatorToolset`.

### 30. Markerless mocap
- **What:** full-body animation from single-camera video.
- **Enable:** free plugin from Fab; not installed in local 5.9.
- **Limits:** Beta; one performer, static camera, Windows only. New tilt correction (on by default) and the default retargeter `RTG_SMPLFN_MH`.
- **Coverage:** UNKNOWN until installed; the MetaHuman Animator toolset may cover it. Worth comparing with our image-to-pose pipeline. **Source:** S1.

### 31. MetaHuman Creator, Collection and Crowd scripting
- **What:** build, dress and spawn MetaHumans by script, including crowd versions.
- **Classes:** `UMetaHumanCharacterEditorSubsystem` (`BuildMetaHuman`, `SpawnMetaHumanActor`, `RequestAutoRigging`), `UMetaHumanCollectionEditingSubsystem` (wardrobe, preview, apply), `AMetaHumanMassSpawner`, `UMetaHumanCrowdPipeline`, `UMetaHumanCrowdStatsLibrary`.
- **Enable:** `P/MetaHuman/MetaHumanCrowd`, experimental, off (also in 5.8).
- **Coverage:** PYTHON. Epic's MetaHuman toolset also sets body shape, skin tone and eye colour.
- **Gotcha:** do not assume it can replace a vertex-animation-texture crowd; compare GPU cost first.

### 32. Mass animation and Mass Characters
- **What:** blend spaces and layered animation on instanced skinned meshes, for large moving crowds.
- **Enable:** `P/Experimental/MassCharacters`, off. **Classes:** `UMassCharacterISKMDataAsset`, `UGameFeatureAction_MassCharactersSetup`.
- **Coverage:** CVAR/PROPERTY for config assets. Runtime logic needs Blueprint or C++. Our `riot_*` tools are separate. **Source:** S1.

## G. World building

### 14. Dynamic Wind
- **What:** wind on Nanite foliage, now with a force mode (gusts, shockwaves, characters pushing plants).
- **Enable:** `P/Experimental/DynamicWind`, off; its own description warns it is extremely experimental. Also in 5.8.
- **Classes:** `UDynamicWindForceComponent` (`SetStrength`, `TriggerShockwave`), `UDynamicWindPushCapsuleComponent`, `UDynamicWindSubsystem` (`UpdateWindParameters`), `UDynamicWindBlueprintLibrary` (`ConvertPivotPainterTreeToSkeletalMesh`).
- **cvars:** `DynamicWind.Mode` (0 parametric, 1 force), `DynamicWind.Force.Enable` (ini + restart).
- **Coverage:** PYTHON. **Gotcha:** only Nanite foliage with skeletal wind data; other trees need converting.

### 33. PCG additions
- **What:** new nodes: concave hull, navigation mesh sampler, trapezoidal decomposition, closest point on spline, landscape grass types, editor switch, texture copy.
- **Entry points:** `UPCGEditorSubsystem` (42 functions). Plugin on by default.
- **Coverage:** DEDICATED: `create_pcg_graph`, `add_pcg_node`, `connect_pcg_nodes`, `execute_pcg_graph`. Our node catalogue was checked against 5.6 only; the new classes are unverified with it. Epic's `UPCGToolset` is an alternative.

### 34. Landscape edit-layer API
- **What:** create landscapes, manage edit layers, and read or write height and paint data from Python.
- **Class:** `ULandscapeEditorSubsystem`: `CreateLandscape`, `CreateEditLayer`, `SetActiveEditLayer`, `ImportHeightmapFromFile`, `ImportWeightmapFromFile`, `SetHeightmapData`, `SetWeightmapData`, `AddTargetLayer` and more.
- **Coverage:** PYTHON. `landscape_import_heightmap` / `landscape_export_heightmap` already handle **heights** on edit layers. The gain is paint layers and layer management.
- **Sources:** S1; `Source/Editor/LandscapeEditor/Public/LandscapeEditorSubsystem.h`.

### 35. Procedural Vegetation Editor
- **What:** node graph for building plants.
- **Enable:** `P/Experimental/ProceduralVegetationEditor`, off; also in 5.8. **Class:** `UProceduralVegetationEditorSubsystem` (`CreateGraph`, `AddNode`, `ExecuteGraph`, `Export`).
- **Coverage:** PYTHON; also exposed to Epic's MCP.

### 36. Mesh Partition / Mesh Terrain
- **What:** terrain built from meshes instead of a heightmap.
- **Class:** `UMeshPartitionToolsetSubsystem` (`CreateRectangleMeshPartition` and others).
- **Coverage:** PYTHON for set-up. Sculpting is UI only.

## H. Platform, pipeline and UI

### 12. Web platform
- **What:** runs projects in a browser (WebAssembly + WebGPU, mobile renderer).
- **Requirements:** Epic's announcement says a **source build and a C++ project**, best in Chrome [S2]. The release notes also say code projects only [S1]. wccftech said Preview 2 allowed Blueprint-only projects [S4]. Follow Epic.
- **Coverage:** UI/C++-ONLY: packaging runs outside the editor. `UWasmTargetSettings` holds settings.
- **Gotcha:** packaged games draw no UI on iPhones with iOS 26.0.1 (UE-419831; fix planned for 5.9.1) [S2].

### 16. Lore version control
- **What:** Epic's version control, using a local or self-hosted server.
- **Enable:** `P/Experimental/LoreSourceControl`, on by default. Experimental per S2 and the plugin file.
- **Coverage:** UNKNOWN. The notes say Python and Unreal MCP can script it. Our `source_control` uses the editor's current provider but is built around Perforce; Lore is untested. Branch Explorer is UI only.

### 40. Performance toolset and Insights MCP
- **What:** Epic's PerfToolset (CSV, GPU, stats), plus a separate server for trace files, `Binaries/Win64/UnrealInsightsMCP.exe` (present locally).
- **Coverage:** DEDICATED for captures: `perf_capture`, `get_frame_timing`. Reading Insights traces needs Epic's server.

### 41. Fab Agent API
- **What:** search and install Fab assets: `UFabToolset` (`SearchFabListings`, `GetFabListingDetails`, `InstallFabListing`, `FabSignIn`). Fab plugin on.
- **Coverage:** EPIC-MCP. The user must sign in and approve licences, purchases and downloads.

### 42. UI: Common UI and UMG view models
- **What:** Common UI input routing (Beta); view-model inheritance and in-world widget depth/velocity (Experimental).
- **Coverage:** EPIC-MCP for these (`UCommonUIToolset`, `UMVVMToolset`). Layout and animation stay with our `read_widget_text`, `write_widget_text`, `widget_animation`, `widget_preview`.

### Also seen, not counted
Blueprint text toolset (we have `read_graph_text` / `write_graph_text`), Rewind Debugger toolset, Texture Graph toolset, OpenXR anchors, Mutable leaving Beta, Chaos edge contacts, content provenance (C2PA), AgentLook fixed-view captures, Semantic Search.

## Deprecations, removals and upgrade notes

From the release notes [S1] unless marked.

**LED plates and media**
- The ImgMedia Process EXR panel is removed, and mip sequences split across folders are no longer supported: they load at base resolution. Use Transcode to EXR or the TMV transcoder.
- HDR media input at Epic/Cinematic quality uses twice the intermediate memory.

**Rendering**
- Old ray-traced shadows are deprecated in favour of MegaLights. Old ray-traced AO, translucency and sky light are off unless `r.RayTracing.AmbientOcclusion.Supported`, `r.RayTracing.Translucency.Supported` or `r.RayTracing.Skylight.Supported` is set; removal will follow.
- Lumen hardware ray tracing needs inline ray tracing (DXR 1.1). The per-feature switches are gone; use `r.Lumen.HardwareRayTracing`. `r.LumenScene.GPUDrivenUpdate` is removed.
- MegaLights Global SDF tracing is removed.
- Renamed: `r.MegaLights.MinSampleWeight` to `r.LightCulling.MinSampleWeight`; `r.MegaLights.LightAttenuationFalloff` to `r.LightCulling.LightAttenuationFalloff`; `RewindDebugger.DebugRender.*` to `UE.DebugDraw.*`.

**Scripting and build**
- Python 3.11 becomes 3.13.
- Visual Studio 2026 is recommended; minimum VS 2022 17.14. MSVC minimum 14.38, recommended 14.50.
- Rebuild and retest BlueprintMCP against the release; our 5.9 checks were on the Preview.
- The file-system derived data cache is deprecated.

**Other**
- Multi-viewport view aspect and Oculus modules removed. MutablePopulation removed (still in the local Preview). Mutable integer parameters become enums.
- Vertex snapping now uses the posed mesh (`Editor.VertexSnapping.UseSkinnedPositions`).
- Plugins in local 5.8 but not local 5.9: GPUReshape (now GPUReshapeEditor), SemanticSearchToolset, UMGToolSet (functions appear to have moved), MetaHumanBodyTracker (Fab install).

**Licence and install**
- The EULA changed on 2026-12-10, and source for 5.9 and later is in a new GitHub repository with looser sharing terms [S2].
- gaming.net reports a seat threshold of $10M, and that live or interactive work above it needs seats while render-only work does not [S5]. **Not checked against the EULA. Someone should read it, because LED shows are live work.**
- Launcher versions before 0.132.0 may install only core components; add "Engine Source" and "Templates & Feature Packs" through "Manage modules and plugins" [S2].

## Top gaps where a dedicated tool would help

1. **Native splat tool:** import PLY/SPZ, set scale, axes and SH degree, place, set depth and tone curve, read the result back, and refuse if NanoGS is enabled. The team has a splat pipeline, and neither we nor Epic has a tool.
2. **nDisplay and more outputs in `shot_render_graph`:** LED viewports, path tracer, layered PSD, 180 degree panorama, APV. The classes are reachable; the value is in checking the frames.
3. **Time Posing and all blend modes:** a new tool plus a wider `pose_tween`, with measured bones. Fits mocap clean-up.
4. **Kimodo generation:** build the section, set prompt, path and seed, start it, wait, and check the result. Starting it probably needs a small C++ bridge.
5. **Composure set-up:** plates, keyer and passes in one call, with a rendered check.

Next in line: landscape paint layers, Dynamic Wind set-up, batch MetaHuman Animator. Not worth building now: marking menus, Canvas generation, Lore, web packaging.

## Not verified

- Nothing was run. Python access is inferred from header flags.
- Epic's blog page (403), the Preview release notes (429) and the video were not read directly; the video's items came from the task brief.
- The release notes were read through a summarising tool, so details may be missing.
- Splats on nDisplay, RenderStream or stereo, for either plugin.
- Whether UE 5.9 splat limits equal the UEFN figures.
- Python control of splat import options; starting Kimodo by script; Lore through `source_control`; adding the new IK ops by script.
- The release changelist, marking menus, and the licence threshold.

## Sources

- **S1** Release notes: https://dev.epicgames.com/documentation/en-us/unreal-engine/unreal-engine-5-9-release-notes
- **S2** Epic forum announcement: https://forums.unrealengine.com/t/unreal-engine-5-9-released/2880274
- **S3** https://digitalproduction.com/2026/11/16/unreal-engine-5-9-preview-agents-canvas-and-a-browser-sized-ambition/
- **S4** https://wccftech.com/unreal-engine-5-9-preview-2-brings-browser-based-gaming-to-blueprint-only-projects-enables-ai-workflows-by-default-and-improves-rendering/
- **S5** https://www.gaming.net/unreal-engine-5-9-adds-experimental-browser-builds-and-ai-tools/
- **S6** Search-result summary only, whose results included https://www.unrealengine.com/news/unreal-engine-5-9-is-now-available
- **S7** https://radiancefields.com/unreal-engine-5-9-preview-adds-experimental-gaussian-splats
- **S8** https://dev.epicgames.com/documentation/fortnite/gaussian-splats-technical-reference-in-uefn
- **S9** https://digitalproduction.com/2026/03/24/nanogaussiansplats-for-ue5/ ; NanoGS plugin source

Features with no source line rest on the local plugin files and headers named in them.
