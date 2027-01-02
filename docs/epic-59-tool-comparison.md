# Epic's UE 5.9 MCP toolsets compared with BlueprintMCP

Measured on 10 December 2026 against UE 5.9 Preview (CL 60738873) with Epic's `ModelContextProtocol` and
`AllToolsets` plugins on: **106 toolsets, 1,872 tools**. BlueprintMCP at commit `0e5bd4e`: 395 tools, the
same on UE 5.6 and 5.8.

How to read it:

- **Covered**: we have tools for the same job. Ours are usually fewer and larger (one tool per job), so the
  tool counts are not comparable.
- **Partly**: the main job is covered, named parts are not.
- **Missing**: no dedicated tool. `run_python` can often still do it by hand.
- **Not needed**: it serves Epic's own in-editor agent, or the agent already has it.

The verdicts come from reading tool names and descriptions on both sides, not from running every Epic tool.
Only Epic's tool list was used; none of Epic's code is in this repository.

**Update, pack 5 (403 tools):** the rows marked *pack 5* below have since been closed or narrowed. The summary counts
are those of the first measurement and were not recomputed.

**Update, pack 6 (408 tools):** the rows marked *pack 6* (structs, abilities, EQS, gameplay cues, texture pixels).

**Update, pack 7 (413 tools):** the rows marked *pack 7* (curve tables, morph targets, Sequencer event keys, media),
plus `upgrade_check`, which Epic does not have: a 5.6 -> 5.8 readiness check that reads a closed project from disk.

**Update, pack 8 (418 tools):** the rows marked *pack 8* (frame timing, Fab), plus three Epic does not have: `view_stills` (many checked
stills of a level in one call), `python_job` (scripts that outlive one request) and `metahuman` (rig, textures and build for a whole folder).

## Summary

| Verdict | Toolsets | Epic tools in them |
|---|---|---|
| Covered | 55 | 1,290 |
| Partly | 19 | 193 |
| Missing | 28 | 372 |
| Not needed | 4 | 17 |

On UE 5.8 and later, everything in the Partly and Missing rows is still reachable through `epic_toolsets`,
`epic_describe` and `epic_call` when Epic's server runs. On UE 5.6 it is not.

## Covered

| Area | Epic toolsets (tools) | Ours |
|---|---|---|
| Blueprints | BlueprintToolset (74), BlueprintDslToolset (7), BlueprintDslTools (4), BlueprintDiffTools (3) | `read_graph_text` / `write_graph_text`, `add_node`, `connect_pins`, `add_variable`, `create_graph`, `diff_blueprints`, `snapshot_graph` / `restore_graph` and the rest of the Blueprint tools |
| Python | PythonScriptingTools (4) | `run_python`, `discover_python_class`, `discover_python_search` |
| Actors, levels, assets | ActorToolset (21), LevelToolset (36), AssetToolset (24), ObjectToolset (7), DataAssetToolset (2) | `spawn_actor`, `set_actor_*`, `replace_actors`, `data_layers`, `level_instances`, `asset_ops`, `validate_assets`, `create_data_asset` |
| Editor state | EditorAppToolset (42), UndoHistoryToolset (4), ConsoleToolset (5), LogsToolset (4) | viewport, selection, PIE, `open_asset_editor`, `undo` / `redo` / transactions, `exec_command`, `get_cvar` / `set_cvar`, `get_output_log` |
| Seeing the editor | SceneCaptureToolset (14) | `vision_mode`, `capture_view`, `viewport_capture`, `shot_capture`, `shot_render`, `shot_stills` |
| Materials | MaterialToolset (25), MaterialInstanceToolset (14) | material graph tools, `snapshot_material_graph`, instance parameter tools |
| Sequencer | LevelSequenceEditorSubsystem (136), LevelSequenceEditorBlueprintLibrary (36), the eleven `SequencerScripting.*` extensions (187), SequencerToolsFunctionLibrary (10), SequenceValidatorSubsystem (2) | `seq_*`, `shot_*`, `validate_sequence`. Ours work per job (bind, key, light, render); the low-level calls stay available through `run_python` |
| Posing and rigs | ControlRigSequencerEditorLibrary (230), ControlRigTools (44), SequencerAnimToolsEditorLibrary (29) | `pose_*`, `cr_build`, `cr_build_modular`, `pose_trail`, `pose_tween`, `pose_snap` |
| Behavior trees | BehaviorTreeToolset (25) | `read_behavior_tree` / `write_behavior_tree`, `behavior_tree_nodes`, `blackboard` |
| StateTree | StateTreeToolset (49) | `read_state_tree` / `write_state_tree`, `state_tree_nodes` (optional add-on) |
| Gameplay tags | GameplayTagsToolset (11) | `gameplay_tags` |
| View models | MVVMToolset (31) | `widget_viewmodel` (optional add-on) |
| Widgets | WidgetBlueprintEditorSubsystem (22), WidgetAnimationToolset (10) | `read_widget_text` / `write_widget_text`, `add_widget`, `widget_animation`, `widget_preview` |
| MetaSounds | MetaSoundAuthoringToolset (24), MetaSoundDiscoveryToolset (5), MetaSoundInspectionToolset (13) | `metasound_nodes`, `metasound_build`, `metasound_read`, `sound_render` |
| Niagara | NiagaraToolset_System (46), _Assets (4), _Component (4), _Info (1), _Blueprint (2) | the Niagara system, emitter, module, renderer and user-parameter tools |
| PCG | PCGToolset (32), PCGEditorSubsystem (42), PCGSpatialToolset (1) | `create_pcg_graph`, `add_pcg_node`, `connect_pcg_nodes`, `execute_pcg_graph`, `pcg_*` user parameters |
| Skills | AgentSkillToolset (4) | `list_skills`, `skill://unreal/{name}` |

## Partly covered

| Epic toolset (tools) | What we have | What is missing |
|---|---|---|
| SourceControlHelpers (38) | `source_control`: status, changelists, check out, add, revert | Submit, sync and discard are left out on purpose |
| StaticMeshToolset (22) | `get_mesh_report`, `mesh_setup` (Nanite, LODs, collision) | *Pack 5:* `import_files` imports mesh files |
| SkeletalMeshToolset (22) | `get_skeleton`, socket tools | *Pack 5:* `import_files`, `physics_asset` (create with `assignToMesh`). *Pack 7:* `morph_targets` (list; rename and remove on 5.8+) |
| UserDefinedStructToolset (14) | `create_struct`, `add_struct_property`, `remove_struct_property` | *Pack 6:* `edit_struct` renames, reorders, sets defaults and tooltips. Type changes stay remove + add |
| UserDefinedEnumToolset (8) | `create_enum`, `edit_enum` | *Pack 5:* covered |
| DataTableToolset (11) | `create_data_table`, `data_table` | *Pack 5:* covered |
| CurveTableToolset (10) | `create_curve_table` | *Pack 7:* `curve_table` reads and edits rows (5.8+: UE 5.6's Python cannot read curve keys) |
| SoundWaveToolset (2) | `sound_render` writes WAV, `audio_report`, `audio_setup` | *Pack 5:* `import_files` imports audio files |
| PrimitiveToolset (4) | `add_component`, `spawn_actor` | One-call cube, sphere, cylinder, cone |
| GASToolsets: GameplayAbility (1), AttributeSet (2) | `gameplay_effect` | *Pack 6:* `gameplay_ability` (tags, cost, cooldown, policies). Attribute sets are listed by `gameplay_effect action=list`; making them is C++ |
| InputToolset (2) | `input_setup` (actions and mapping contexts) | *Pack 5:* `pie_input` |
| PerfToolset: Stats (4), CsvProfiler (5), GpuProfiler (1) | `perf_capture`, `get_frame_timing` | *Pack 8:* `level_timing` (saved level as a game, both eyes, medians per GPU pass from the CSV profiler) |
| SlateInspectorToolset (30), WidgetFinderSubsystem (8) | `ui_find`, `ui_click`, `ui_set_text` | The full editor UI tree and its properties |
| WidgetStaticAnalysisToolset (5) | `widget_preview` flags overflow | The other static checks |
| SequencerDirectorToolset (4) | `seq_tracks` | *Pack 7:* `seq_events` (event keys calling a function on a bound actor, director compiled). Conditions remain |

## Missing

| Epic toolset (tools) | What it does | Worth porting for stage and game work? |
|---|---|---|
| PhysicsAssetToolset (17) | Bodies, shapes and constraints of a physics asset | *Pack 5:* `physics_asset` (bodies, shapes, constraint limits) |
| NavMeshToolset (21) | Read-only questions about the navigation mesh, path finding | *Pack 5:* `nav_query` (info, path, project, random, rebuild) |
| EnvironmentQueryToolset (14) | EQS queries for AI | *Pack 6:* `eqs` (generators and tests as text, run in the editor level or the game) |
| GameplayCueToolset (7), AbilitySystemInspectorToolset (4) | Gameplay cues; live abilities, effects and attributes of an actor | *Pack 5:* `ability_inspect` for the live part. *Pack 6:* `gameplay_cue` (static and actor notifies, cue tags) |
| ConfigSettingsToolset (12) | Project and editor settings by section | *Pack 5:* `project_settings` |
| TextureToolset (4) | Import an image, read pixels, export PNG | *Pack 5:* `import_files` imports images. *Pack 6:* `texture_pixels` (values, region statistics, PNG/EXR export) |
| StringTableToolset (9) | Localisation string tables | Maybe |
| CurveAtlasToolset (13) | Colour gradient atlases | Maybe |
| PluginToolset (24), LiveCodingToolset (3) | Create and enable plugins, compile C++ in the running editor | Maybe, for C++ projects |
| AutomationTestToolset (7) | Find and run Unreal automation tests | Maybe |
| RewindDebuggerToolset (10) | Inspect a recorded play session | Maybe |
| CommonUIToolset (15), UMGDebuggerSubsystem (6), SlateDebuggerSubsystem (9) | Debug focus and input routing of UI during play | Maybe |
| DataflowAgentToolset (23), DataflowScriptingSubsystem (47) | Dataflow graphs (cloth, destruction) | Only if a project uses Dataflow |
| DeformerGraphScriptingSubsystem (62) | Deformer graphs | Only if a project uses them |
| TextureGraphTools (18) | TextureGraph assets | Only if a project uses them |
| ChaosClothAssetToolset (7) | Cloth assets on skeletal meshes | Only if a project uses cloth |
| GameFeaturesToolset (14), DataRegistryTools (7) | Game Feature plugins, data registries | Only for large modular games |
| ConversationTools (7), WorldConditionTools (2) | Read dialogue graphs and world conditions | Unlikely |
| CheatsToolset (2) | Run cheat commands during play | Unlikely (`exec_command` does most of it) |
| TemplateSequenceEditorSubsystem (2) | Template sequences | Unlikely |
| FabToolset (6) | Search Fab and install bought assets | Not rebuilt: *pack 8:* `fab_library` drives it, picks the install option and reports when the files have arrived |

## Not needed

| Epic toolset (tools) | Why |
|---|---|
| FileSystemToolset (9), MediaToolset (4) | The agent already reads and writes files and images. *Pack 7:* `media_plate` (video and image-sequence plates for LED walls) |
| AIAssistantToolset (2), AgentPluginToolset (2) | For Epic's own in-editor agent panel |
| `Graph`, `Node`, `Pin` entries in Epic's list | Shared parameter types, not toolsets |

## Only in BlueprintMCP

UE 5.6 support, `vision_mode`, graph snapshot and restore, the measured previz tools (`pose_*`, `shot_*`,
`anim_*`), retargeting and IK rig setup (`ikrig_create`, `retarget_*`), Anim Blueprint tools, blend spaces,
montages, landscape heightmaps, lighting tools, `widget_preview`, loudness reports, Riot Crowd, Pose Search.
