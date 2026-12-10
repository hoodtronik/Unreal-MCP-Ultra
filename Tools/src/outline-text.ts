// Outline text: a tree asset (behavior tree, StateTree) as indented lines, one node per line.
//
//   Selector #BTComposite_Selector_0
//     service DefaultFocus(BlackboardKey=Target)
//     MoveTo(BlackboardKey=Target, AcceptableRadius=100)
//
// CLAUDE-NOTE (2026-12-10): pure text <-> lines, no Unreal calls; values are read and written exactly like widget text
// (../widget-text.ts). A line is: [keyword] Label[(Property=value, ...)] [#id] [-> target]. The #id is how a line finds
// the node it was read from; a line without one makes a new node.
import { formatValues, Reader, WidgetTextError } from "./widget-text.js";

export { WidgetTextError as OutlineTextError };

export interface OutlineLine {
  line: number; parent: number; kind: string; class: string; id?: string; props?: Record<string, string>; target?: string;
}
export interface OutlineNode {
  depth: number; kind: string; class: string; id?: string; props?: Record<string, string>; target?: string; notes?: string[];
}

/** keywords: the words that may start a line (decorator, service, ...). A line without one is of kind "node". */
export function parseOutline(source: string, keywords: string[]): OutlineLine[] {
  const out: OutlineLine[] = [];
  const open: { indent: number; index: number }[] = [];
  source.split(/\r?\n/).forEach((raw, index) => {
    if (!raw.trim() || /^\s*\/\//.test(raw)) return;
    const r = new Reader(raw, index + 1);
    const lead = /^\s*/.exec(raw)![0];
    if (lead.includes("\t") && lead.includes(" ")) r.fail("the indent mixes tabs and spaces");
    const indent = lead.length;
    r.space();
    const label = (): string | undefined => (raw[r.i] === '"' ? r.quoted() : r.match(/^\/[^\s(#]+|^[\w.]+/));
    let first = label() ?? r.fail(`expected a node, found "${raw.slice(r.i, r.i + 20)}"`);
    let kind = "node";
    r.space();
    if (keywords.includes(first) && r.i < raw.length && !/^[(#]|^->|^\/\//.test(raw.slice(r.i)) && raw[r.i - 1] === " ") {
      kind = first;
      first = label() ?? r.fail(`expected a name after ${kind}`);
    }
    const node: OutlineLine = { line: r.line, parent: -1, kind, class: first };
    if (r.take("(")) node.props = r.values();
    if (r.take("#")) node.id = r.match(/^[\w.-]+/) ?? r.fail("expected an id after #");
    if (r.take("->")) { r.space(); node.target = label() ?? r.fail("expected a target after ->"); }
    r.space();
    if (r.i < raw.length && !raw.startsWith("//", r.i)) r.fail(`did not expect "${raw.slice(r.i, r.i + 30)}"`);

    while (open.length && open[open.length - 1].indent >= indent) open.pop();
    if (open.length) node.parent = open[open.length - 1].index;
    open.push({ indent, index: out.length });
    out.push(node);
  });
  return out;
}

const word = (v: string) => (/^(\/[^\s(#"]+|[\w.]+)$/.test(v) ? v : `"${v.replace(/\\/g, "\\\\").replace(/"/g, '\\"')}"`);

export function formatOutline(nodes: OutlineNode[]): string {
  return nodes.map((n) => {
    const props = formatValues(n.props);
    return `${"  ".repeat(n.depth)}${n.kind === "node" ? "" : `${n.kind} `}${word(n.class)}${props ? `(${props})` : ""}${n.id ? ` #${n.id}` : ""}` +
      `${n.target ? ` -> ${word(n.target)}` : ""}${n.notes?.length ? `  // ${n.notes.join("; ")}` : ""}`;
  }).join("\n");
}
