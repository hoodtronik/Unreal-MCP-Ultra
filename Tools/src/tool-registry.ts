import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";

import { registerReadTools } from "./tools/read.js";
import { registerMutationTools } from "./tools/mutation.js";
import { registerVariableTools } from "./tools/variables.js";
import { registerParamTools } from "./tools/params.js";
import { registerGraphTools } from "./tools/graphs.js";
import { registerBuildGraphTools } from "./tools/build-graph.js";
import { registerGraphTextTools } from "./tools/graph-text.js";
import { registerWidgetTextTools } from "./tools/widget-text.js";
import { registerGameSystemsTools } from "./tools/game-systems.js";
import { registerStateTreeTools } from "./tools/state-tree.js";
import { registerContentPlayTools } from "./tools/content-play.js";
import { registerPack6Tools } from "./tools/pack6.js";
import { registerPack7Tools } from "./tools/pack7.js";
import { registerAudioTools } from "./tools/audio.js";
import { registerInterfaceTools } from "./tools/interfaces.js";
import { registerDispatcherTools } from "./tools/dispatchers.js";
import { registerComponentTools } from "./tools/components.js";
import { registerSnapshotTools } from "./tools/snapshot.js";
import { registerValidationTools } from "./tools/validation.js";
import { registerUtilityTools } from "./tools/utility.js";
import { registerDiscoveryTools } from "./tools/discovery.js";
import { registerDiffBlueprintsTools } from "./tools/diff-blueprints.js";
import { registerUserTypeTools } from "./tools/user-types.js";
import { registerMaterialReadTools } from "./tools/material-read.js";
import { registerMaterialMutationTools } from "./tools/material-mutation.js";
import { registerAnimationTools } from "./tools/animation-mutation.js";
import { registerLevelActorTools } from "./tools/level-actors.js";
import { registerActorQueryTools } from "./tools/actor-query.js";
import { registerSpatialTools } from "./tools/spatial.js";
import { registerCameraTools } from "./tools/camera.js";
import { registerViewModeTools } from "./tools/view-mode.js";
import { registerPIERuntimeTools } from "./tools/pie-runtime.js";
import { registerSublevelTools } from "./tools/sublevels.js";
import { registerEditorUtilityTools } from "./tools/editor-utils.js";
import { registerSelectionTools } from "./tools/selection.js";
import { registerEditorUITools } from "./tools/editor-ui.js";
import { registerCVarTools } from "./tools/cvars.js";
import { registerLandscapeTools } from "./tools/landscape.js";
import { registerOutputLogTools } from "./tools/output-log.js";
import { registerScreenshotTools } from "./tools/screenshot.js";
import { registerPIELifecycleTools } from "./tools/pie-lifecycle.js";
import { registerContentBrowserTools } from "./tools/content-browser.js";
import { registerUndoRedoTools } from "./tools/undo-redo.js";
import { registerWidgetTools } from "./tools/widgets.js";
import { registerLevelTools } from "./tools/level.js";
import { registerNiagaraTools } from "./tools/niagara.js";
import { registerRunPythonTools } from "./tools/run-python.js";
import { registerDiscoverPythonTools } from "./tools/discover-python.js";
import { registerEpicBridgeTools } from "./tools/epic-bridge.js";
import { registerGroomTools } from "./tools/groom.js";
import { registerMirrorTableTools } from "./tools/mirror-table.js";
import { registerPcgTools } from "./tools/pcg.js";
import { registerPcgAuthoringTools } from "./tools/pcg-authoring.js";
import { registerDataAssetTools } from "./tools/data-assets.js";
import { registerProfilingTools } from "./tools/profiling.js";
import { registerVisionTools } from "./tools/vision.js";
import { registerLightingTools } from "./tools/lighting.js";
import { registerActorStateTools } from "./tools/actor-state.js";
import { registerRiotCrowdTools } from "./tools/riot-crowd.js";
import { registerPosingTools } from "./tools/posing.js";
import { registerRetargetTools } from "./tools/retarget.js";
import { registerShotTools } from "./tools/shot.js";
import { registerPropTools } from "./tools/props.js";
import { registerWalkTools } from "./tools/walk.js";
import { registerBlendSpaceTools } from "./tools/anim-guard.js";
import { registerPoseLibraryTools } from "./tools/poselib.js";
import { registerAnimRuleTools } from "./tools/anim-rules.js";
import { registerAnimBakeTools } from "./tools/anim-bake.js";
import { registerPoseSpaceTools } from "./tools/pose-space.js";
import { registerPoseTweenTools } from "./tools/pose-tween.js";
import { registerPoseLayerTools } from "./tools/pose-layer.js";
import { registerPoseFkTools } from "./tools/pose-fk.js";
import { registerMontageTools } from "./tools/montage.js";
import { registerPoseSearchTools } from "./tools/pose-search.js";
import { registerPoseAssetTools } from "./tools/pose-asset.js";
import { registerMasterTools } from "./tools/master.js";
import { registerShotFollowTools } from "./tools/shot-follow.js";
import { registerSeqPropertyTools } from "./tools/seq-property.js";
import { registerShotRigTools } from "./tools/shot-rig.js";
import { registerRenderPassTools } from "./tools/render-passes.js";
import { registerShotShakeTools } from "./tools/shot-shake.js";
import { registerClipTools } from "./tools/clip.js";
import { registerSeqBindTools } from "./tools/seq-bind.js";
import { registerPoseTrailTools } from "./tools/pose-trail.js";
import { registerAnimFbxTools } from "./tools/anim-fbx.js";
import { registerSeqCurveTools } from "./tools/seq-curve.js";
import { registerAnimStitchTools } from "./tools/anim-stitch.js";
import { registerAimOffsetTools } from "./tools/aim-offset.js";
import { registerCrAuthorTools } from "./tools/cr-author.js";
import { registerSeqConstrainTools } from "./tools/seq-constrain.js";
import { registerTakeRecordTools } from "./tools/take-record.js";
import { registerRtLiveTools } from "./tools/rt-live.js";
import { registerObjectIdTools } from "./tools/object-ids.js";
import { registerShotStillsTools } from "./tools/shot-stills.js";
import { registerShotLookTools } from "./tools/shot-look.js";
import { registerShotLightTools } from "./tools/shot-light.js";
import { registerAnimEditTools } from "./tools/anim-edit.js";
import { registerRenderGraphTools } from "./tools/render-graph.js";
import { registerAnimNodeMeasureTools } from "./tools/anim-node-measure.js";
import { registerViewportPilotTools } from "./tools/viewport-pilot.js";
import { registerSkelFbxTools } from "./tools/skel-fbx.js";
import { registerPoseStatueTools } from "./tools/pose-statue.js";
import { registerAssetOpsTools } from "./tools/asset-ops.js";
import { registerLevelOpsTools } from "./tools/level-ops.js";
import { registerProductionCheckTools } from "./tools/production-checks.js";
import { registerSeqTracksTools } from "./tools/seq-tracks.js";
import { registerSeqSubsequenceTools } from "./tools/seq-subsequence.js";
import { registerShotSightlineTools } from "./tools/shot-sightlines.js";
import { registerDynMontageTools } from "./tools/dyn-montage.js";
import { registerBlendProfileTools } from "./tools/blend-profile.js";
import { registerViewStillsTools } from "./tools/view-stills.js";
import { registerPythonJobTools } from "./tools/python-job.js";
import { registerLevelTimingTools } from "./tools/level-timing.js";
import { registerMetaHumanTools } from "./tools/metahuman.js";
import { registerFabLibraryTools } from "./tools/fab-library.js";

// CLAUDE-NOTE: single source of truth for "every tool-registration function + a human-friendly
// category label", consumed by index.ts (real registration), batch-schema-invariant.test.ts
// (schema auditing), and agent-config.ts (capability-reference generation). Before this existed,
// the same ~40-line import/call list was independently maintained in two places (index.ts and the
// test file) — exactly the kind of silent-drift risk route-parity.test.ts exists to catch for HTTP
// routes. Add new tool files here, not directly in index.ts.
export interface ToolRegistration {
  register: (server: McpServer) => void;
  category: string;
}

export const TOOL_REGISTRATIONS: ToolRegistration[] = [
  { register: registerReadTools, category: "Blueprint Read" },
  { register: registerMutationTools, category: "Blueprint Mutation" },
  { register: registerVariableTools, category: "Blueprint Variables" },
  { register: registerParamTools, category: "Blueprint Function Params" },
  { register: registerGraphTools, category: "Blueprint Graphs" },
  { register: registerBuildGraphTools, category: "Blueprint Graph Batch-Build" },
  { register: registerGraphTextTools, category: "Blueprint Graph as Text" },
  { register: registerWidgetTextTools, category: "Widget Blueprint as Text" },
  { register: registerAudioTools, category: "Audio and MetaSound" },
  { register: registerGameSystemsTools, category: "Game Systems (AI, Tags, Abilities, Input)" },
  { register: registerStateTreeTools, category: "StateTree and View Models (optional sibling plugin)" },
  { register: registerContentPlayTools, category: "Import, Data Tables, Navigation and Play-time Checks" },
  { register: registerPack6Tools, category: "Structs, Texture Pixels, Abilities, Gameplay Cues and EQS" },
  { register: registerPack7Tools, category: "Engine Upgrade Check, LED Video Plates, Curve Tables, Morph Targets and Sequencer Events" },
  { register: registerInterfaceTools, category: "Blueprint Interfaces" },
  { register: registerDispatcherTools, category: "Blueprint Event Dispatchers" },
  { register: registerComponentTools, category: "Blueprint Components" },
  { register: registerSnapshotTools, category: "Graph Snapshot/Diff/Restore" },
  { register: registerValidationTools, category: "Blueprint Validation" },
  { register: registerUtilityTools, category: "Asset Utility" },
  { register: registerDiscoveryTools, category: "Class/Type Discovery" },
  { register: registerDiffBlueprintsTools, category: "Blueprint Diff" },
  { register: registerUserTypeTools, category: "Structs/Enums" },
  { register: registerMaterialReadTools, category: "Material Read" },
  { register: registerMaterialMutationTools, category: "Material Mutation" },
  { register: registerAnimationTools, category: "Animation Blueprints" },
  { register: registerLevelActorTools, category: "Level Actor Mutation" },
  { register: registerActorQueryTools, category: "Level Actor Query" },
  { register: registerSpatialTools, category: "Spatial Queries" },
  { register: registerCameraTools, category: "Viewport Camera" },
  { register: registerViewModeTools, category: "Viewport View Mode" },
  { register: registerPIERuntimeTools, category: "PIE Runtime" },
  { register: registerSublevelTools, category: "Sublevels" },
  { register: registerEditorUtilityTools, category: "Editor Utility" },
  { register: registerSelectionTools, category: "Editor Selection" },
  { register: registerEditorUITools, category: "Editor UI" },
  { register: registerCVarTools, category: "Console Variables" },
  { register: registerLandscapeTools, category: "Landscape" },
  { register: registerOutputLogTools, category: "Output Log" },
  { register: registerScreenshotTools, category: "Screenshots" },
  { register: registerPIELifecycleTools, category: "PIE Lifecycle" },
  { register: registerContentBrowserTools, category: "Content Browser" },
  { register: registerUndoRedoTools, category: "Undo/Redo" },
  { register: registerWidgetTools, category: "UMG Widgets" },
  { register: registerLevelTools, category: "Level Management" },
  { register: registerNiagaraTools, category: "Niagara" },
  { register: registerRunPythonTools, category: "Python Bridge" },
  { register: registerDiscoverPythonTools, category: "Python API Discovery" },
  { register: registerEpicBridgeTools, category: "Epic Native MCP Bridge" },
  { register: registerGroomTools, category: "Groom" },
  { register: registerMirrorTableTools, category: "Mirror Data Tables" },
  { register: registerPcgTools, category: "PCG" },
  { register: registerPcgAuthoringTools, category: "PCG Authoring" },
  { register: registerDataAssetTools, category: "Asset Creation" },
  { register: registerProfilingTools, category: "Profiling" },
  { register: registerVisionTools, category: "Vision" },
  { register: registerLightingTools, category: "Lighting" },
  { register: registerPosingTools, category: "Posing (Control Rig)" },
  { register: registerRetargetTools, category: "IK Rig / Retarget / Pose Assets" },
  { register: registerShotTools, category: "Previz Shots (cameras)" },
  { register: registerPropTools, category: "Props (held / attached)" },
  { register: registerWalkTools, category: "Locomotion (walk paths, foot QA)" },
  { register: registerBlendSpaceTools, category: "Blend Spaces (1D/2D, verified)" },
  { register: registerPoseLibraryTools, category: "Pose Library (Control Rig poses)" },
  { register: registerAnimRuleTools, category: "Anim Blueprint rules + runtime check" },
  { register: registerAnimBakeTools, category: "Bake Sequencer performance to AnimSequence" },
  { register: registerPoseSpaceTools, category: "Control Rig space switching and animation constraints" },
  { register: registerPoseTweenTools, category: "Control Rig tween / breakdown poses" },
  { register: registerPoseLayerTools, category: "Additive (layered) Control Rig over a clip" },
  { register: registerPoseFkTools, category: "Auto FK Control Rig for any skeleton" },
  { register: registerMontageTools, category: "Anim montages (create, sections, verified playback)" },
  { register: registerPoseSearchTools, category: "Pose Search / Motion Matching (optional sibling plugin)" },
  { register: registerPoseAssetTools, category: "Pose Assets + Pose Blender check" },
  { register: registerMasterTools, category: "Master sequence shot assembly + scratch audio" },
  { register: registerShotFollowTools, category: "Keyed follow camera (pan / truck + focus pull)" },
  { register: registerSeqPropertyTools, category: "Keyed property tracks + sequence lights" },
  { register: registerShotRigTools, category: "Camera rigs (rail dolly, crane)" },
  { register: registerRenderPassTools, category: "Movie Render Queue passes, AA, EXR, audio" },
  { register: registerShotShakeTools, category: "Handheld camera shake (keyed noise)" },
  { register: registerClipTools, category: "Anim clip inspect + procedural clips" },
  { register: registerSeqBindTools, category: "Sequence bindings (possess/rebind) + FBX in/out" },
  { register: registerPoseTrailTools, category: "Motion trails (measured + drawn)" },
  { register: registerAnimFbxTools, category: "Skeletal animation FBX in/out" },
  { register: registerSeqCurveTools, category: "Curve editing (interpolation, tangents, infinity)" },
  { register: registerAnimStitchTools, category: "Stitch root-motion clips without pops" },
  { register: registerAimOffsetTools, category: "Aim Offset verification" },
  { register: registerCrAuthorTools, category: "Control Rig authoring (FBIK rig, verified)" },
  { register: registerSeqConstrainTools, category: "Actor constraints in Sequencer (keyed on/off)" },
  { register: registerTakeRecordTools, category: "Take Recorder (record live actors, verified)" },
  { register: registerRtLiveTools, category: "Runtime retargeting (verified vs offline)" },
  { register: registerObjectIdTools, category: "Object ID / segmentation pass (MRQ)" },
  { register: registerShotStillsTools, category: "Multi-camera stills + MRQ presets" },
  { register: registerShotLookTools, category: "Camera look (DoF, grading) verified by renders" },
  { register: registerShotLightTools, category: "Camera-relative key/fill/rim lights verified by renders" },
  { register: registerAnimEditTools, category: "Clip editing (crop, notifies, curves, markers, rate)" },
  { register: registerRenderGraphTools, category: "Movie Render Graph (beauty + clean plate)" },
  { register: registerAnimNodeMeasureTools, category: "Measure AnimGraph node behaviour" },
  { register: registerViewportPilotTools, category: "Pilot a camera in the viewport" },
  { register: registerSkelFbxTools, category: "Skeletal mesh FBX import/export (verified)" },
  { register: registerPoseStatueTools, category: "Pose statues (PoseableMesh)" },
  { register: registerSeqTracksTools, category: "Sequencer fade / marks / track mute-lock-rename" },
  { register: registerSeqSubsequenceTools, category: "Subsequences (verified time mapping)" },
  { register: registerShotSightlineTools, category: "Shot sightlines / overlaps" },
  { register: registerDynMontageTools, category: "Dynamic montages (clip on a slot, verified)" },
  { register: registerBlendProfileTools, category: "Blend profiles / masks (C++)" },
  { register: registerAssetOpsTools, category: "Asset housekeeping + static mesh setup" },
  { register: registerLevelOpsTools, category: "Bulk actor replace, data layers, level instances" },
  { register: registerProductionCheckTools, category: "Source control, performance capture, sequence checks" },
  { register: registerViewStillsTools, category: "Checked high-resolution stills" },
  { register: registerPythonJobTools, category: "Long Python jobs" },
  { register: registerLevelTimingTools, category: "Level frame timing outside the editor (VR)" },
  { register: registerMetaHumanTools, category: "MetaHuman rig, textures and build" },
  { register: registerFabLibraryTools, category: "Fab library and store (Epic's MCP server)" },
  // CLAUDE-NOTE: actor-state.ts existed with three working tools (set_actor_mobility,
  // set_actor_visibility, set_actor_physics), matching C++ handlers and registered routes — but was
  // never listed here, so none of them were ever exposed to a client. route-parity.test.ts could
  // not catch it: the routes ARE referenced in src/, just from a file nothing calls. Found by
  // comparing the live server's tool count (238) against the source count (241).
  { register: registerActorStateTools, category: "Actor State" },
  // CLAUDE-NOTE: riot tools are ALWAYS registered, even though the C++ feature is optional. The
  // repo's convention is registered-but-reporting-unavailable rather than conditionally-absent:
  // a tool that vanishes gives an agent no way to discover why, whereas riot_get_capabilities
  // answering "featureInstalled: false" with install instructions is actionable. The tools detect
  // the missing routes via 404 and return RIOT_FEATURE_NOT_INSTALLED.
  { register: registerRiotCrowdTools, category: "Riot Crowd (optional)" },
];
