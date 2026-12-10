import type { Skill } from "./types.js";

// CLAUDE-NOTE: agents kept missing engine features newer than their training data, or proposing 5.8/5.9
// features in a 5.6 project. This is the short "does Unreal already do this, and how do I reach it" map.
// The evidence, gotchas and sources per feature are in docs/engine-features/ue-5.x.md; update both together.
// Routes were read from engine headers, not run. When one is proven or disproven live, say so here.

export const engineFeaturesSkill: Skill = {
  name: "engine-features",
  description: "What UE 5.6, 5.7, 5.8 and 5.9 can do, by job: which version has it, how to turn it on, and how to drive it. Read before building something Unreal may already have",
  content: `# Engine Features by Version (5.6 to 5.9)

Researched 2026-12-10 from Epic's release notes and the engine headers. **The routes below were found in headers,
not run.** Try one on throwaway content before relying on it. Details, gotchas and sources:
docs/engine-features/ue-5.6.md ... ue-5.9.md in the BlueprintMCP repository.

## How to use this
1. Find the engine version first: run_python \`unreal.SystemLibrary.get_engine_version()\`.
2. Find the job below. "5.8+" means it does not exist, or is not scriptable, before 5.8.
3. Check that the plugin is enabled. "off" = enable it in the project and restart. ASK the user before enabling a
   plugin, changing a project rendering setting or restarting: it affects the whole team and can recompile shaders.
4. Confirm the class with discover_python_class, then use run_python. Python names are snake_case without U/A.
5. EXP = experimental: fine for tests, not for a live show without the user's agreement.

A dedicated tool of this server beats raw Python when both exist: it checks its own result.

## Lighting and rendering
- Many shadowed lights: MegaLights. EXP in 5.6, beta 5.7, production 5.8. set_renderer_mode(megaLights).
- Layered materials: Substrate. Beta in 5.6, production from 5.7. Project setting r.Substrate, restart. New 5.7+
  projects get it on; upgraded ones keep their setting. Nodes via add_material_expression.
- Smoke/fire volumes: HeterogeneousVolumeComponent, 5.6+. Shadows are off: r.HeterogeneousVolumes.Shadows.
- Swirly vintage bokeh: DepthOfFieldPetzvalBokeh on the camera post process, 5.6+ (set its bOverride_ flag too).
- Film-quality depth of field in renders: AccumulationDOF plugin, 5.8+, EXP, off.
- Anti-aliasing without temporal ghosting: SMAA, r.AntiAliasingMethod 5, 5.7+, EXP when introduced.
- Cheaper Lumen: Lumen Lite = Medium GI, 5.8+, beta. No traced reflections.
- Glow through fog: bEnableFSSS on ExponentialHeightFogComponent, 5.8+, EXP.
- Toon look: Substrate toon BSDF + ToonProfile, 5.8+, EXP.
- Overlapping glass and smoke sorting: AVBOIT, r.OIT.Method, 5.9.
- GPU cost per pass: exec_command ProfileGPU, then get_output_log, 5.6+. Frame totals: perf_capture.

## Rendering out (plugin MovieRenderPipeline, off)
- Normal jobs: shot_render, shot_stills, shot_render_passes, shot_render_graph (beauty + clean plate).
- Not in our tools, add graph nodes in Python (MovieGraphConfig.create_node_by_class):
  very large frames (bEnableHighResolutionTiling) and 360 panorama (MovieGraphDeferredPanoramicNode) 5.6+;
  MP4, ProRes, multipart EXR 5.6+; per-layer light changes (MovieGraphLightModifierNode) 5.8+;
  nDisplay wall viewports 5.8+ (inner camera only from 5.9); PSD, 180 degree panorama, APV 5.9.
- From 5.8 Epic adds new render features only to the graph, not to the older presets.

## LED wall, compositing and media
- Video on a surface: MediaPlateComponent, 5.6+. Very large plates: Tiled Mipmap Video (TmvMedia), 5.8+, EXP, off.
- Live keying and compositing: new Composure = plugin Composite, 5.7+, beta in 5.8, off. CompositeActor + layers.
  The old Composure plugin is something else. 5.9 adds CompositeEditorLibrary.create_default_composite_actor.
- Layered Photoshop files as planes: PSDImporter, 5.6+, EXP, off. NDI input: NDIMedia, 5.6+, EXP, off.
- Motion graphics: cloners and effectors (ClonerEffector), 3D text, Motion Design (Avalanche). Beta 5.6, production 5.7+.
- Nothing here is proven through disguise RenderStream. Test on that output before promising it.

## Animation and Sequencer
- Posing, walking, retargeting, cameras: use the pose_*, anim_*, retarget_*, seq_* and shot_* tools on every version.
- Better retargets between body shapes: floor, stretch and crotch operations 5.7+; override sets 5.8+; body-contact
  ops (RelativeIKOp) 5.7+ EXP. Through IKRetargeterController; retarget_setup adds only the defaults.
- Secondary motion in a rig: Control Rig Physics, EXP 5.6, beta and on in 5.8.
- Layering clips and rigs in one track: Animation Mixer (MovieSceneAnimMixer), EXP, off. Scriptable in 5.8+.
- Dense mocap clean-up: Time Posing (SequencerAnimToolsEditorLibrary) and 15 key blend modes
  (ControlRigSequencerEditorLibrary.blend_values_on_selected), 5.9. pose_tween does the basic blend everywhere.
- Motion from a text prompt: NVIDIA Kimodo (AnimGenOffline + Kimodo), 5.9, EXP. Needs the user's Hugging Face
  token and big downloads; no scripted Generate call was found; some weights are research-only.

## MetaHumans
- Create or edit a MetaHuman by script: 5.8+ only, MetaHumanCharacterEditorSubsystem (try_add_object_to_edit first,
  remove_object_to_edit always last). In 5.6 the Creator is in the editor but has NO script functions.
- Face animation from a voice recording or face video: MetaHumanPerformance, **5.6+**, plugin MetaHuman (off).
  Follow Epic's scripts in Engine/Plugins/MetaHuman/MetaHumanAnimator/Content/Python. 5.9 also has Epic toolsets.
- Body animation from one ordinary video: 5.8+, EXP, separate Fab plugin MetaHumanBodyTracker.
- Live face from webcam or microphone: MetaHumanLiveLink, 5.6+; creating the source by script only in 5.8+.

## Crowds
- Instanced skinned meshes + AnimBank: 5.6+, maturity unclear. Alternative to vertex animation textures.
- MetaHuman crowds: MetaHumanCrowd, 5.8+, EXP, off. In 5.8 its Build step is not scriptable.
- Measure either one against a vertex-animation-texture crowd before switching.

## Worlds
- Scattering and layout: PCG. Beta and off in 5.6, production from 5.7 and on in 5.8. Use the pcg tools.
  list_pcg_nodes is a fixed 5.6 list: newer nodes work by class name (polygon and spline operators, scene capture, Python node).
- Gaussian splats: 5.6/5.7 need the third-party NanoGS plugin (PLY). No native support in 5.8 and no 5.8 NanoGS build
  was found. 5.9 has native splats (plugin GaussianSplat, EXP, off; PLY and SPZ; unlit, drawn after fog).
  Never enable NanoGS and native splats together: both define GaussianSplatActor.
- Dense trees: Nanite Foliage, 5.7+, EXP (r.Nanite.Foliage needs ini + restart). Wind: DynamicWind, 5.7+, EXP, off;
  gusts and pushes 5.9. Growing trees: ProceduralVegetationEditor, 5.7+, EXP, off.
- Terrain from meshes: Mesh Terrain (MeshPartition), 5.8+, EXP. Landscape paint layers by script:
  LandscapeEditorSubsystem, 5.9. Heights on every version: landscape_import_heightmap.
- Correct sun, moon and stars for a date and place: CelestialVault, EXP 5.6, beta 5.8. Not together with spawn_sky.

## AI inside the editor
- Epic's MCP server: 5.8+. Reach it with epic_toolsets, epic_describe, epic_call.
- Claude Code or Codex panel (Unreal Assistant): 5.9. It loads the user's own MCP servers too.
- Unreal Canvas (generated images and meshes): 5.9, EXP. Needs the user's paid API keys; no scripted generate call found.
- Never change the panel's access level, enter keys or accept licences for the user.

## Not drivable by an agent
World Bookmarks, Ease Curve Tool, Direct Mesh Controls, Sandboxed Editing, radial marking menus, sculpting brushes, web packaging.
Say so and offer the nearest tool instead of clicking blindly.

## Moving a project from 5.6 to 5.8: warn about these
- Every third-party plugin needs a 5.8 build (NanoGS: none found).
- The picture can change: pre-exposure default for cached lighting, fog in Lumen reflections, Medium GI is now Lumen
  Lite, the path tracer hides single-sided back faces. Compare renders.
- Python functions with several return values now return them in declaration order (Epic's notes). Check unpacking.
- Windows audio uses WASAPI: test multichannel output. Remote Control function calls need an allow list.
- Pausing the game now pauses Sequencer's clock (Sequencer.AllowPausedClock 0 restores the old way).
- MetaHuman DNA assets need converting. Landscapes without edit layers are converted on load.
- 5.9: EXR mip sequences split across folders load at base resolution only; Python 3.11 becomes 3.13.
Work on a copy of the project, never the original.
`,
};
