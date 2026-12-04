# Known gap: no way to set a custom event's Category (Details-panel button section)

<!-- CLAUDE-NOTE: Filed 2026-12-04 by Claude Code while adding state buttons to
     BP_StadiumCrowdControl (MyLab_5_6). -->

## Symptom

`add_node` with `nodeType: "CustomEvent"` and `callInEditor: true` makes a working Details-panel
button, but there is no way to set the event's **Category**. Every button therefore lands in a
separate **"Default"** section of the Details panel instead of next to the variables it drives (here
the `Crowd` category holding `CrowdState`, `UseWave`, ...). Within a section the buttons sort
alphabetically by function name, so the order cannot be set either except by naming.

The category lives in the node's user metadata (`FKismetUserDeclaredFunctionMetadata::Category`),
a non-UPROPERTY struct, so no generic property-setting tool can reach it. A `run_python` route
was not tried.

## Workaround used

Name the events so that alphabetical order is the order wanted and the label reads well:
`0 Sit Idle`, `1 Sit Cheer`, `2 Stand Cheer`, `3 Stand Idle`, `4 Wave` (UE displays the function
name as the button label, so the numbers also show which `CrowdState` value each button sets).
The section is still titled "Default".

## Suggested fix

Accept an optional `category: string` on `add_node` / `build_graph` for `CustomEvent` (and on the
function-creation tool, for Call-In-Editor functions), and set it before compile:

```cpp
if (UK2Node_CustomEvent* CE = Cast<UK2Node_CustomEvent>(Node))
{
    CE->GetUserDefinedMetaData().Category = FText::FromString(Category);
}
```

Serialize it back in the node JSON next to `callInEditor`, and add a regression test beside the
`callInEditor` ones in `Tools/test/tools/add-node.test.ts`.

## Real cost

Small per Blueprint, but every editor-button tool built through the MCP looks unfinished: its
controls are split across two Details sections, and a user has to know to look under "Default".
