import { NODE_WIDTH } from './canvasGeometry';
import type { CanvasEdge, CanvasNode } from './workflowModel';

export const MIN_CANVAS_SCALE = 0.05;
const COLUMN_GAP = 180;
const ROW_GAP = 76;
const LAYOUT_MARGIN = 100;

/** Place dependency stages in columns using the actual height of each rendered node. */
export function arrangeCanvasNodes(
  nodes: CanvasNode[],
  edges: CanvasEdge[],
  heightOf: (node: CanvasNode) => number,
): CanvasNode[] {
  const ids = new Set(nodes.map((node) => node.id));
  const incoming = new Map<string, Set<string>>();
  const outgoing = new Map<string, Set<string>>();
  for (const edge of edges) {
    if (!ids.has(edge.source) || !ids.has(edge.target) || edge.source === edge.target) continue;
    if (!incoming.has(edge.target)) incoming.set(edge.target, new Set());
    if (!outgoing.has(edge.source)) outgoing.set(edge.source, new Set());
    incoming.get(edge.target)!.add(edge.source);
    outgoing.get(edge.source)!.add(edge.target);
  }
  const remaining = new Map(nodes.map((node) => [node.id, incoming.get(node.id)?.size || 0]));
  const queue = nodes.filter((node) => !remaining.get(node.id)).map((node) => node.id);
  const depth = new Map(queue.map((id) => [id, 0]));
  for (let index = 0; index < queue.length; index++) {
    const id = queue[index];
    for (const next of outgoing.get(id) || []) {
      depth.set(next, Math.max(depth.get(next) || 0, (depth.get(id) || 0) + 1));
      const count = (remaining.get(next) || 0) - 1;
      remaining.set(next, count);
      if (!count) queue.push(next);
    }
  }
  // Keep even incomplete or cyclic drafts visible and separated.
  const groups = new Map<number, CanvasNode[]>();
  for (const node of nodes) {
    const stage = depth.get(node.id) || 0;
    groups.set(stage, [...(groups.get(stage) || []), node]);
  }
  const positions = new Map<string, { x: number; y: number; height: number }>();
  const heights = new Map(nodes.map((node) => [node.id, heightOf(node)]));
  for (const stage of [...groups.keys()].sort((a, b) => a - b)) {
    const column = groups.get(stage)!;
    const parentCenter = (node: CanvasNode) => {
      const parents = [...(incoming.get(node.id) || [])]
        .map((id) => positions.get(id)).filter((position) => position !== undefined);
      return parents.length
        ? parents.reduce((sum, parent) => sum + parent.y + parent.height / 2, 0) / parents.length
        : Number.POSITIVE_INFINITY;
    };
    // Stable ordering retains the order of parallel branches when parents share a stage.
    column.sort((a, b) => parentCenter(a) - parentCenter(b) || nodes.indexOf(a) - nodes.indexOf(b));
    const total = column.reduce((sum, node) => sum + heights.get(node.id)!, 0) + (column.length - 1) * ROW_GAP;
    const previousCenters = column.flatMap((node) => [...(incoming.get(node.id) || [])]
      .map((id) => positions.get(id)).filter((position) => position !== undefined)
      .map((position) => position.y + position.height / 2));
    const center = previousCenters.length
      ? previousCenters.reduce((sum, value) => sum + value, 0) / previousCenters.length
      : LAYOUT_MARGIN + total / 2;
    let y = Math.max(LAYOUT_MARGIN, center - total / 2);
    for (const node of column) {
      const height = heights.get(node.id)!;
      positions.set(node.id, { x: LAYOUT_MARGIN + stage * (NODE_WIDTH + COLUMN_GAP), y, height });
      y += height + ROW_GAP;
    }
  }
  return nodes.map((node) => {
    const position = positions.get(node.id)!;
    return { ...node, x: position.x, y: position.y };
  });
}

export function fitCanvasNodes(
  nodes: CanvasNode[], heightOf: (node: CanvasNode) => number, width: number, height: number,
): { scale: number; offset: { x: number; y: number } } {
  const minX = Math.min(...nodes.map((node) => node.x));
  const minY = Math.min(...nodes.map((node) => node.y)) - 28;
  const maxX = Math.max(...nodes.map((node) => node.x + NODE_WIDTH));
  const maxY = Math.max(...nodes.map((node) => node.y + heightOf(node)));
  const boundsWidth = Math.max(1, maxX - minX);
  const boundsHeight = Math.max(1, maxY - minY);
  const scale = Math.max(MIN_CANVAS_SCALE, Math.min(1.2,
    Math.max(1, width - 120) / boundsWidth, Math.max(1, height - 160) / boundsHeight));
  return { scale, offset: {
    x: (width - boundsWidth * scale) / 2 - minX * scale,
    y: (height - boundsHeight * scale) / 2 - minY * scale,
  } };
}
