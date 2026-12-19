import { describe, expect, it } from 'vitest';
import { arrangeCanvasNodes, fitCanvasNodes, MIN_CANVAS_SCALE } from './canvasLayout';
import { NODE_WIDTH } from './canvasGeometry';
import type { CanvasEdge, CanvasNode } from './workflowModel';

const node = (id: string): CanvasNode => ({
  id, kind: 'operation', title: id, description: '', x: 0, y: 0, outputsToCanvas: true,
});
const edge = (source: string, target: string, suffix = ''): CanvasEdge => ({
  id: source + target + suffix, source, target, sourcePort: 'out', targetPort: 'in',
});

describe('canvas layout', () => {
  it('spaces expanded nodes by their rendered heights and separates dependencies', () => {
    const nodes = ['a', 'b', 'c', 'd'].map(node);
    const heights: Record<string, number> = { a: 800, b: 1100, c: 600, d: 300 };
    const arranged = arrangeCanvasNodes(nodes, [edge('a', 'c'), edge('b', 'c'), edge('c', 'd'), edge('c', 'd', '2')],
      (item) => heights[item.id]);
    const [a, b, c, d] = arranged;
    expect(a.x).toBe(b.x);
    expect(b.y).toBeGreaterThanOrEqual(a.y + heights.a + 28);
    expect(c.x).toBeGreaterThan(a.x + NODE_WIDTH);
    expect(d.x).toBeGreaterThan(c.x + NODE_WIDTH);
  });

  it('fits large workflows using rendered heights and allows zoom below 35%', () => {
    const nodes = [{ ...node('a'), x: 100, y: 100 }, { ...node('b'), x: 10000, y: 3000 }];
    const view = fitCanvasNodes(nodes, () => 1800, 1200, 900);
    expect(view.scale).toBeLessThan(0.35);
    expect(view.scale).toBeGreaterThanOrEqual(MIN_CANVAS_SCALE);
    expect((10000 + NODE_WIDTH) * view.scale + view.offset.x).toBeLessThan(1200);
    expect((3000 + 1800) * view.scale + view.offset.y).toBeLessThan(900);
  });
});
