import type { ResultRecord } from '../../framework/backend/streamfindApiClient';
import type { VariableOutputBinding, WorkflowSubgraphDefinition } from '../../framework/backend/protocol';
import type { CanvasNode } from '../workflow/workflowModel';

export type AnchorScope = { path: string; iteration?: number };

export function parseAnchorScope(path = '') {
  const iteration = /\/iteration:(\d+)\/key:([^/]+)/.exec(path);
  return {
    path: path.replace(/\/iteration:\d+\/key:[^/]+/g, ''),
    iteration: iteration ? Number(iteration[1]) : undefined,
    key: iteration?.[2],
  };
}

export function anchorChildPath(parent: string, id: string, definition: { id: string; version: number }, loop: boolean) {
  const child = `${loop ? 'for_each' : 'call'}:${id}/subgraph:${definition.id}@${definition.version}`;
  return parent ? `${parent}/${child}` : child;
}

export function anchorIterations(results: ResultRecord[], path: string) {
  const items = new Map<number, string>();
  for (const result of results) {
    const scope = parseAnchorScope(result.scope_path);
    if ((scope.path === path || scope.path.startsWith(path + '/')) && scope.iteration !== undefined)
      items.set(scope.iteration, scope.key || String(scope.iteration));
  }
  return [...items].sort(([a], [b]) => a - b).map(([index, key]) => ({ index, key }));
}

type EditorScope = { nodeId: string; definition: { id: string; version: number }; isFunction?: boolean };

/** Build the same scope for Play and the iteration picker, even while results refresh. */
export function scopedExecutionContext(editors: EditorScope[], selections: Record<string, number>, results: ResultRecord[]) {
  let path = '';
  const iterations: { loop_path: string; index: number; key?: string }[] = [];
  for (const editor of editors) {
    path = anchorChildPath(path, editor.nodeId, editor.definition, !editor.isFunction);
    if (editor.isFunction) continue;
    const choices = anchorIterations(results, path);
    const index = selections[path] ?? 0;
    const key = choices.find((item) => item.index === index)?.key;
    iterations.push({ loop_path: path, index, ...(key ? { key } : {}) });
  }
  return { path, iterations };
}

/** Recover the loop containing a published result, including results inside calls. */
export function anchorResultLoopPath(results: ResultRecord[]) {
  for (const result of results) {
    const match = /^(.*?)\/iteration:\d+\/key:[^/]+/.exec(result.scope_path || '');
    if (match) return match[1];
  }
  return undefined;
}

/** Variable reads and writes reference the original artifact, whose producer can be another node. */
export function variableAnchorResults(results: ResultRecord[], bindings: VariableOutputBinding[],
  scope: AnchorScope, nodeId: string, port: string): ResultRecord[] {
  const expectedPath = scope.path ? `${scope.path}/node:${nodeId}` : '';
  const ids = new Set(bindings.filter((binding) => {
    const actual = parseAnchorScope(binding.scope_path);
    return binding.node_id === nodeId && actual.path === expectedPath &&
      (scope.iteration === undefined || actual.iteration === scope.iteration);
  }).map((binding) => binding.output_result_ids[port]).filter(Boolean));
  return results.filter((result) => result.status === 'published' && ids.has(result.result_id));
}

/** Resolve a visible output through function boundaries to its published producer. */
export function anchorResults(results: ResultRecord[], scope: AnchorScope, node: CanvasNode, port: string,
  definitions: WorkflowSubgraphDefinition[], bindings: VariableOutputBinding[] = []): ResultRecord[] {
  const call = node.forEachCall || node.subgraphCall;
  if (call) {
    const definition = definitions.find((item) => item.id === call.subgraph_id && item.version === call.version);
    const output = definition?.outputs.find((item) => item.id === port.replace(/^output:/, ''));
    if (!definition || !output) return [];
    const path = anchorChildPath(scope.path, node.id, definition, !!node.forEachCall);
    const iteration = node.forEachCall ? scope.iteration ?? 0 : scope.iteration;
    const nestedLoop = definition.for_each_calls?.find((item) => item.id === output.source_operation);
    const nestedCall = definition.subgraph_calls?.find((item) => item.id === output.source_operation);
    return anchorResults(results, { path, iteration }, {
      id: String(output.source_operation), kind: nestedLoop ? 'for_each' : nestedCall ? 'subgraph_call' : 'operation',
      title: '', description: '', x: 0, y: 0, outputsToCanvas: true,
      forEachCall: nestedLoop, subgraphCall: nestedCall,
    }, output.source_port, definitions, bindings);
  }
  const referenced = variableAnchorResults(results, bindings, scope, node.id, port);
  if (referenced.length) return referenced;
  return results.filter((result) => {
    if (result.status !== 'published' || (result.output_port || result.output_port_id || result.contract_id) !== port) return false;
    const actual = parseAnchorScope(result.scope_path);
    return scope.path
      ? actual.path === `${scope.path}/node:${node.id}` && (scope.iteration === undefined || actual.iteration === scope.iteration)
      : !actual.path && result.producer_instance === node.id;
  }).sort((a, b) => (b.created_at || '').localeCompare(a.created_at || '') || b.result_id.localeCompare(a.result_id));
}
