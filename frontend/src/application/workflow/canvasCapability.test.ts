import { describe, expect, it } from 'vitest';
import type { CanvasNode } from './workflowModel';
import { canvasNodeCapability } from './canvasCapability';
import { nodePorts, typeClass, typeIcon } from './portModel';

describe('dynamic workflow node capabilities', () => {
  it('keeps For each semantic guidance and module metadata while exposing dynamic ports', () => {
    const node: CanvasNode = {
      id: '3', kind: 'for_each', title: 'For each', description: 'Node definition',
      x: 200, y: 120, outputsToCanvas: true, capabilityId: 'streamfind.controls.for_each',
      dynamicPorts: { inputs: [], outputs: [] },
    };
    const capability = canvasNodeCapability(node, [{
      kind: 'operation',
      canonical_id: 'streamfind.controls.for_each',
      label: 'For each from ontology',
      definition: 'Ontology definition.',
      plugin: 'streamfind',
      module_id: 'streamfind.controls',
      module_label: 'Controls from ontology',
      interface: { invocation_model: 'workflow_construct', guidance: 'Ontology guidance.' },
      parameters: [], result: {}, effects: {},
    } as never]);

    expect(capability).toMatchObject({
      label: 'For each from ontology',
      definition: 'Ontology definition.',
      module_label: 'Controls from ontology',
      interface: { guidance: 'Ontology guidance.' },
    });
  });

  it('exposes typed anchors for parent loop ports and body boundaries', () => {
    const execution = { id: 'execution', label: 'Execute', direction: 'input' as const,
      schema: { type: 'execution' }, semantic_contract: 'execution_flow' };
    const next = { id: 'next', label: 'Next', direction: 'output' as const,
      schema: { type: 'execution' }, semantic_contract: 'execution_flow' };
    const capabilities = [{ canonical_id: 'streamfind.controls.for_each',
      input_ports: [execution], output_ports: [next] }] as never;
    const nodes: CanvasNode[] = [
      {
        id: '3', kind: 'for_each', title: 'For each', description: 'Loop body',
        x: 200, y: 120, outputsToCanvas: true, capabilityId: 'streamfind.controls.for_each',
        dynamicPorts: {
          inputs: [
            { id: 'input:items', label: 'Items', direction: 'input', schema: { type: 'array', items: { type: 'string' } } },
            { id: 'input:delimiter', label: 'delimiter', direction: 'input', schema: { type: 'string' } },
          ],
          outputs: [
            { id: 'output:table', label: 'table', direction: 'output', schema: { type: 'table' } },
            { id: 'output:records', label: 'records', direction: 'output', schema: { type: 'array', items: { type: 'json' } } },
          ],
        },
      },
      {
        id: '__for_each_input__', kind: 'subgraph_input', title: 'Loop inputs', description: '',
        x: 80, y: 180, outputsToCanvas: true,
        dynamicPorts: {
          inputs: [],
          outputs: [{ id: 'item', label: 'item', direction: 'output', schema: { type: 'string' } }],
        },
      },
      {
        id: '__for_each_output__', kind: 'subgraph_output', title: 'Loop outputs', description: '',
        x: 1060, y: 180, outputsToCanvas: false,
        dynamicPorts: {
          inputs: [{ id: 'table', label: 'table', direction: 'input', schema: { type: 'table' } }],
          outputs: [],
        },
      },
    ];

    const [loop, bodyInput, bodyOutput] = nodes.map((node) =>
      nodePorts(canvasNodeCapability(node, capabilities)),
    );

    expect(loop.inputs.map(({ id, typeKey }) => [id, typeKey])).toEqual([
      ['input:items', 'structured_value'],
      ['input:delimiter', 'string'],
      ['execution', 'execution:execution_flow'],
    ]);
    expect(loop.outputs.map(({ id, typeKey }) => [id, typeKey])).toEqual([
      ['output:table', 'table'],
      ['output:records', 'structured_value'],
      ['next', 'execution:execution_flow'],
    ]);
    expect(bodyInput.outputs[0]).toMatchObject({ id: 'item', typeKey: 'string' });
    expect(bodyOutput.inputs[0]).toMatchObject({ id: 'table', typeKey: 'table' });
    expect(typeClass(loop.inputs[0].schema?.type === 'array' ? 'array<string>' : 'unknown')).toBe('sf-port-type-array-string');
    expect(typeIcon(bodyOutput.inputs[0].typeKey)).toBe('fa-solid fa-table');
  });

  it('renders If True and False as execution outputs on the main canvas', () => {
    const node: CanvasNode = {
      id: '9', kind: 'if', title: 'If', description: 'Route by condition.',
      x: 420, y: 180, outputsToCanvas: true, capabilityId: 'streamfind.controls.if',
      dynamicPorts: {
        inputs: [{ id: 'input:condition', label: 'Condition', direction: 'input',
          schema: { type: 'boolean' } }],
        outputs: [
          { id: 'true', label: 'True', direction: 'output', schema: { type: 'execution' },
            semantic_contract: 'execution_flow' },
          { id: 'false', label: 'False', direction: 'output', schema: { type: 'execution' },
            semantic_contract: 'execution_flow' },
        ],
      },
    };

    const ports = nodePorts(canvasNodeCapability(node, [{ canonical_id: 'streamfind.controls.if',
      input_ports: [{ id: 'execution', label: 'Execute', direction: 'input', schema: { type: 'execution' } }],
      output_ports: node.dynamicPorts?.outputs,
    }] as never));
    expect(ports.inputs.map(({ id, schema }) => [id, schema?.type])).toContainEqual(['execution', 'execution']);
    expect(ports.outputs.map(({ id, schema }) => [id, schema?.type])).toEqual([
      ['true', 'execution'], ['false', 'execution'],
    ]);
    expect(typeClass(ports.outputs[0].typeKey)).toBe('sf-port-type-execution');
  });
});
