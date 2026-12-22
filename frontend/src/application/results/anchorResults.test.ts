import { describe, expect, it } from 'vitest';
import type { ResultRecord } from '../../framework/backend/streamfindApiClient';
import type { WorkflowSubgraphDefinition } from '../../framework/backend/protocol';
import type { CanvasNode } from '../workflow/workflowModel';
import { anchorChildPath, anchorIterations, anchorResultLoopPath, anchorResults, parseAnchorScope, scopedExecutionContext, variableAnchorResults } from './anchorResults';

const result = (id: string, scope: string, port = 'values'): ResultRecord => ({
  result_id: id, scope_path: scope, output_port: port, producer_instance: 'runtime',
  producer_operation: 'op', contract_id: 'real_array', representation: 'json',
  workflow_revision: 1, status: 'published',
});
const call: CanvasNode = { id: '12', kind: 'for_each', title: 'For each', description: '',
  x: 0, y: 0, outputsToCanvas: true, forEachCall: { id: 12, subgraph_id: 'body', version: 1,
    max_iterations: 10, max_work_items: 10, empty_input_policy: 'fail' } };
const body: WorkflowSubgraphDefinition = { id: 'body', version: 1, inputs: [], operations: [],
  connections: [], outputs: [{ id: 'out', schema: {}, source_operation: 4, source_port: 'values' }] };
const path = anchorChildPath('', '12', body, true);
const records = [result('first', path + '/iteration:0/key:aaa/node:4'),
  result('second', path + '/iteration:1/key:bbb/node:4'),
  result('other', 'for_each:13/subgraph:body@1/iteration:1/key:bbb/node:4')];

describe('canvas result anchors', () => {
  it('always sends the selected iteration for Play while results are loading', () => {
    const editors = [
      { nodeId: '12', definition: { id: 'analyze_flow', version: 1 } },
      { nodeId: '69', definition: { id: 'calculate_plate_height', version: 1 }, isFunction: true },
    ];
    const loop = 'for_each:12/subgraph:analyze_flow@1';
    const nested = loop + '/call:69/subgraph:calculate_plate_height@1';
    const inventory = [result('second', nested + '/iteration:1/key:bbb/node:49')];
    expect(scopedExecutionContext(editors, {}, []).iterations).toEqual([{ loop_path: loop, index: 0 }]);
    expect(scopedExecutionContext(editors, { [loop]: 1 }, inventory)).toEqual({
      path: nested, iterations: [{ loop_path: loop, index: 1, key: 'bbb' }],
    });
    expect(scopedExecutionContext(editors, { [loop]: 1 }, [])).toEqual({
      path: nested, iterations: [{ loop_path: loop, index: 1 }],
    });
  });
  it('resolves variable outputs by reference across producers and selected iterations', () => {
    const inventory = [result('initial', ''), result('updated', 'other/node:9')];
    const bindings = [
      { node_id: '4', scope_path: path + '/iteration:0/key:aaa/node:4', output_result_ids: { values: 'initial' } },
      { node_id: '4', scope_path: path + '/iteration:1/key:bbb/node:4', output_result_ids: { values: 'updated' } },
    ];
    expect(variableAnchorResults(inventory, bindings, { path, iteration: 0 }, '4', 'values')[0]?.result_id).toBe('initial');
    expect(anchorResults(inventory, { path, iteration: 1 }, { ...call, id: '4', kind: 'operation', forEachCall: undefined },
      'values', [], bindings)[0]?.result_id).toBe('updated');
    expect(variableAnchorResults(inventory, bindings, { path, iteration: 2 }, '4', 'values')).toEqual([]);
  });
  it('finds the runtime loop boundary even when function calls precede the iteration', () => {
    const runtimePath = path + '/call:66/subgraph:correct_baseline@1';
    const scoped = result('nested', runtimePath + '/iteration:3/key:abc/node:4');
    expect(anchorResultLoopPath([scoped])).toBe(runtimePath);
    expect(anchorIterations([scoped], runtimePath)).toEqual([{ index: 3, key: 'abc' }]);
    expect(anchorResultLoopPath([result('root', '')])).toBeUndefined();
  });
  it('resolves loop outputs for the selected iteration without mixing calls', () => {
    expect(anchorResults(records, { path: '', iteration: 0 }, call, 'output:out', [body]).map((r) => r.result_id)).toEqual(['first']);
    expect(anchorResults(records, { path: '', iteration: 1 }, call, 'output:out', [body]).map((r) => r.result_id)).toEqual(['second']);
  });
  it('resolves a function inside a loop and exposes iteration keys', () => {
    const wrapper = { ...body, id: 'wrapper', outputs: [{ id: 'out', schema: {}, source_operation: 7, source_port: 'output:out' }],
      subgraph_calls: [{ id: 7, subgraph_id: 'body', version: 1 }] };
    const wrapperPath = anchorChildPath('', '12', wrapper, true);
    const nestedPath = anchorChildPath(wrapperPath, '7', body, false);
    const nested = result('nested', nestedPath + '/iteration:1/key:bbb/node:4');
    expect(parseAnchorScope(nested.scope_path)).toEqual({ path: nestedPath + '/node:4', iteration: 1, key: 'bbb' });
    expect(anchorIterations([nested], wrapperPath)).toEqual([{ index: 1, key: 'bbb' }]);
    expect(anchorResults([nested], { path: '', iteration: 1 }, { ...call,
      forEachCall: { ...call.forEachCall!, subgraph_id: 'wrapper' } }, 'output:out', [wrapper, body])[0]?.result_id).toBe('nested');
  });
});
