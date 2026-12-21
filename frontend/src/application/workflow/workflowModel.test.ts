import { describe, expect, it } from 'vitest';
import type { WorkflowDefinition } from '../../framework/backend/protocol';
import {
  canvasWorkflow,
  collectForEachBodyDefinition,
  connectionOrderMarkerPosition,
  extractWorkflowFunction,
  exportWorkflowFunction,
  importWorkflowFunction,
  forEachNodePorts,
  ifNodePorts,
  LOOP_INPUT_NODE_ID,
  LOOP_OUTPUT_NODE_ID,
  nextCanvasNodeNumber,
  recordCanvasHistory,
  redoCanvasHistory,
  undoCanvasHistory,
  workflowFingerprint,
  workflowLayout,
  workflowToCanvas,
} from './workflowModel';
import { portMatchesPort } from './portModel';

describe('workflow model', () => {
  it('transfers nested function definitions and rejects conflicting versions', () => {
    const leaf = { id: 'leaf', version: 1, inputs: [], outputs: [], operations: [], connections: [] };
    const root = { ...leaf, id: 'root', subgraph_calls: [{ id: 1, subgraph_id: 'leaf', version: 1 }] };
    const bundle = exportWorkflowFunction({ subgraph_id: 'root', version: 1 }, [root, leaf]);
    expect(bundle.subgraphs.map((item) => item.id)).toEqual(['root', 'leaf']);
    expect(importWorkflowFunction(bundle, [leaf]).definitions).toHaveLength(2);
    expect(() => importWorkflowFunction(bundle, [{ ...leaf, inputs: [{ id: 'x', schema: { type: 'string' }, targets: [] }] }])).toThrow('different definition');
    expect(() => importWorkflowFunction({ ...bundle, subgraphs: [root] }, [])).toThrow('Missing function dependency');
  });
  it('encapsulates selected operations and reconnects only external data edges', () => {
    const capabilities = { operations: ['source', 'middle', 'sink'].map((id) => ({
      canonical_id: id, parameters: [],
      input_ports: [{ id: 'value', label: 'Value', direction: 'input', schema: { type: 'string' } }],
      output_ports: [{ id: 'value', label: 'Value', direction: 'output', schema: { type: 'string' } }],
    })) } as never;
    const nodes = ['source', 'middle', 'sink'].map((id, index) => ({
      id: String(index + 1), kind: 'operation' as const, capabilityId: id, title: id,
      description: '', x: index * 400, y: 0, outputsToCanvas: true,
    }));
    const edges = [
      { id: 'a', source: '1', sourcePort: 'value', target: '2', targetPort: 'value' },
      { id: 'b', source: '2', sourcePort: 'value', target: '3', targetPort: 'value' },
    ];
    const result = extractWorkflowFunction(nodes, edges, ['2'], 'function_one', '4', capabilities);
    expect(result.definition.operations.map((node) => node.id)).toEqual([2]);
    expect(result.definition.inputs[0].targets[0].operation_id).toBe(2);
    expect(result.definition.outputs[0].source_operation).toBe(2);
    expect(result.edges.map((edge) => [edge.source, edge.target])).toEqual([['1', '4'], ['4', '3']]);
  });
  it('retains existing function calls when extracting a larger function', () => {
    const capabilities = { operations: ['source', 'sink'].map((id) => ({
      canonical_id: id, parameters: [],
      input_ports: [{ id: 'value', label: 'Value', direction: 'input', schema: { type: 'string' } }],
      output_ports: [{ id: 'value', label: 'Value', direction: 'output', schema: { type: 'string' } }],
    })) } as never;
    const nodes = [
      { id: '1', kind: 'operation' as const, capabilityId: 'source', title: 'Source', description: '', x: 0, y: 0, outputsToCanvas: true },
      { id: '2', kind: 'subgraph_call' as const, title: 'Trace', description: '', x: 400, y: 0, outputsToCanvas: true,
        subgraphCall: { id: 2, subgraph_id: 'trace', version: 1 },
        dynamicPorts: {
          inputs: [{ id: 'input:path', label: 'Path', direction: 'input' as const, schema: { type: 'string' } }],
          outputs: [{ id: 'output:values', label: 'Values', direction: 'output' as const, schema: { type: 'string' } }],
        } },
      { id: '3', kind: 'operation' as const, capabilityId: 'sink', title: 'Sink', description: '', x: 800, y: 0, outputsToCanvas: true },
    ];
    const edges = [
      { id: 'a', source: '1', sourcePort: 'value', target: '2', targetPort: 'input:path' },
      { id: 'b', source: '2', sourcePort: 'output:values', target: '3', targetPort: 'value' },
    ];
    const result = extractWorkflowFunction(nodes, edges, ['2'], 'outer', '4', capabilities);
    expect(result.definition.subgraph_calls).toEqual([{ id: 2, subgraph_id: 'trace', version: 1, position: { x: 400, y: 0 } }]);
    expect(result.definition.inputs[0].targets[0].target_port).toBe('input:path');
    expect(result.definition.outputs[0].source_port).toBe('output:values');
    const leaf = { id: 'trace', version: 1, inputs: [], outputs: [], operations: [], connections: [] };
    const saved = canvasWorkflow(result.nodes, result.edges, capabilities, 1, {}, 1, { subgraphs: [result.definition, leaf] });
    expect(saved.subgraphs?.map((definition) => definition.id)).toEqual(['outer', 'trace']);
  });
  it('round-trips repeated function calls and definitions referenced inside a loop', () => {
    const definition = {
      id: 'trace', version: 1,
      inputs: [{ id: 'path', schema: { type: 'string' }, targets: [{ operation_id: 1, target_port: 'parameter:path' }] }],
      outputs: [{ id: 'values', schema: { type: 'array', items: { type: 'real' } }, source_operation: 1, source_port: 'values' }],
      operations: [{ id: 1, operation: 'read', parameters: {} }], connections: [],
    };
    const loop = {
      id: 'loop', version: 1, inputs: [], outputs: [], operations: [], connections: [],
      subgraph_calls: [{ id: 2, subgraph_id: 'trace', version: 1 }],
    };
    const workflow = {
      metadata: { name: 'Test', description: 'Test', schema_version: 3, workflow_id: 'test', version: 1, definition_revision: 1 },
      operations: [], subgraphs: [definition, loop],
      subgraph_calls: [{ id: 2, subgraph_id: 'trace', version: 1 }, { id: 3, subgraph_id: 'trace', version: 1 }],
      for_each_calls: [{ id: 4, subgraph_id: 'loop', version: 1, max_iterations: 10, max_work_items: 100, empty_input_policy: 'fail' as const }],
      connections: [{ source_operation: 2, source_port: 'output:values', target_operation: 3, target_port: 'input:path' }],
    } satisfies WorkflowDefinition;
    const capabilities = { operations: [] } as never;
    const canvas = workflowToCanvas(workflow, capabilities);
    expect(canvas.nodes.find((node) => node.id === '2')?.dynamicPorts?.outputs[0].id).toBe('output:values');
    const saved = canvasWorkflow(canvas.nodes, canvas.edges, capabilities, 1, workflow.metadata, 1, canvas.structures);
    expect(saved.subgraph_calls?.map((call) => call.id)).toEqual([2, 3]);
    expect(saved.subgraphs).toHaveLength(2);
    expect(saved.connections).toEqual(workflow.connections);
  });
  it('places connection numbers on the drawn curve', () => {
    expect(connectionOrderMarkerPosition({ x: 0, y: 0 }, { x: 200, y: 100 }, 1, 1))
      .toEqual({ x: 100, y: 50 });
    const first = connectionOrderMarkerPosition({ x: 0, y: 0 }, { x: 200, y: 100 }, 1, 2);
    const second = connectionOrderMarkerPosition({ x: 0, y: 0 }, { x: 200, y: 100 }, 2, 2);
    expect(first.x).toBeLessThan(100);
    expect(second.x).toBeGreaterThan(100);
  });
  it('produces deterministic canvas layout positions', () => {
    expect(workflowLayout(0)).toEqual({ x: 700, y: 650 });
    expect(workflowLayout(3)).toEqual({ x: 700, y: 990 });
  });

  it('finds the next canvas node number from existing ids', () => {
    expect(nextCanvasNodeNumber([{ id: 'operation-2' }, { id: 'operation-8' }] as never)).toBe(9);
    expect(nextCanvasNodeNumber([])).toBe(1);
  });

  it('fingerprints equivalent workflows independently of object key order', () => {
    const first: WorkflowDefinition = {
      metadata: { name: 'Workflow', description: 'Workflow definition.', schema_version: 3, workflow_id: 'workflow', version: 1, definition_revision: 1 },
      operations: [],
      connections: [],
    };
    const second: WorkflowDefinition = {
      connections: [],
      metadata: { name: 'Workflow', description: 'Workflow definition.', schema_version: 3, workflow_id: 'workflow', version: 1, definition_revision: 1 },
      operations: [],
    };
    expect(workflowFingerprint(first)).toBe(workflowFingerprint(second));
  });

  it('serializes canvas nodes and edges through the backend capability contract', () => {
    const workflow = canvasWorkflow(
      [{ id: '1', capabilityId: 'sf:run', x: 10, y: 20 } as never],
      [{ id: 'edge-1', source: '1', sourcePort: 'out', target: '2', targetPort: 'in' } as never],
      {
        operations: [{ canonical_id: 'sf:run', parameters: [{ name: 'known', schema: { type: 'string' } }] }],
      } as never,
      3,
    );
    expect(workflow).toMatchObject({ metadata: { version: 3 }, operations: [{ operation: 'sf:run', position: { x: 10, y: 20 } }] });
    expect(workflow.connections).toEqual([
      { source_operation: 1, source_port: 'out', target_operation: 2, target_port: 'in' },
    ]);
  });

  it('round-trips the saved open or closed Parameters section for each operation node', () => {
    const capabilities = {
      operations: [{
        canonical_id: 'streamfind.inputs.read_csv',
        label: 'Read CSV',
        parameters: [{ name: 'pref_label', schema: { type: 'string' } }],
      }],
    } as never;
    const closedNode = {
      id: '1', kind: 'operation', capabilityId: 'streamfind.inputs.read_csv',
      title: 'Read CSV', description: 'Read a CSV file.',
      x: 100, y: 200, outputsToCanvas: true, parametersExpanded: false,
    } as const;
    const closedWorkflow = canvasWorkflow([closedNode], [], capabilities, 1);
    expect(closedWorkflow.operations[0].parameters_expanded).toBe(false);

    const reopened = workflowToCanvas(closedWorkflow, capabilities);
    expect(reopened.nodes[0].parametersExpanded).toBe(false);
    expect(canvasWorkflow(reopened.nodes, [], capabilities, 1).operations[0].parameters_expanded).toBe(false);

    const defaultOpenWorkflow = canvasWorkflow([{
      id: '1', kind: 'operation', capabilityId: 'streamfind.inputs.read_csv',
      title: 'Read CSV', description: 'Read a CSV file.',
      x: 100, y: 200, outputsToCanvas: true,
    }], [], capabilities, 1);
    expect(defaultOpenWorkflow.operations[0].parameters_expanded).toBe(true);
    expect(workflowFingerprint(closedWorkflow)).not.toBe(workflowFingerprint(defaultOpenWorkflow));
  });

  it('updates arbitrary workflow metadata without duplicating the workflow revision', () => {
    const workflow = canvasWorkflow([], [], { operations: [] } as never, 15, {
      owner: 'web-app',
      purpose: 'metadata update test',
    });
    expect(workflow.metadata).toEqual({
      name: 'Untitled workflow',
      description: 'Describe the purpose of this workflow.',
      owner: 'web-app',
      purpose: 'metadata update test',
      schema_version: 3,
      workflow_id: 'workflow',
      version: 15,
      definition_revision: 15,
    });
    expect(workflow.metadata.version).toBe(15);
  });

  it('hydrates canvas nodes from a workflow using capability metadata', () => {
    const result = workflowToCanvas(
      {
        metadata: { name: 'Workflow', description: 'Workflow definition.', schema_version: 3, workflow_id: 'workflow', version: 1, definition_revision: 1 },
        operations: [{ id: 1, operation: 'sf:run', parameters: { known: 'value' } }],
        connections: [],
      },
      { operations: [{ canonical_id: 'sf:run', label: 'Run', definition: 'Execute', parameters: [] }] } as never,
    );
    expect(result.nodes[0]).toMatchObject({ title: 'Run', capabilityId: 'sf:run', x: 700, y: 650 });
  });

  it('round-trips dynamically exposed visual for-each ports with source types', () => {
    const subgraph = {
      id: 'loop_body', version: 1,
      input_node_position: { x: 84, y: 172 },
      output_node_position: { x: 1090, y: 196 },
      inputs: [
        { id: 'item', schema: { type: 'string' }, targets: [{ operation_id: 2, target_port: 'parameter:path' }] },
        { id: 'delimiter', schema: { type: 'string' }, targets: [{ operation_id: 2, target_port: 'parameter:delimiter' }] },
      ],
      outputs: [
        { id: 'table', schema: { type: 'table' }, source_operation: 2, source_port: 'table',
          pref_label: 'Current table', definition: 'Table produced for this iteration.' },
      ],
      operations: [{ id: 2, operation: 'streamfind.inputs.read_csv', parameters: { path: 'input.csv' }, position: { x: 500, y: 240 } }],
      connections: [],
    };
    const forEachCallWithUnknownField = {
      id: 3, subgraph_id: 'loop_body', version: 1, max_iterations: 10,
      max_work_items: 100, max_output_bytes: 1048576, empty_input_policy: 'fail' as const,
      position: { x: 720, y: 320 },
    };
    const workflow: WorkflowDefinition = {
      metadata: { name: 'Loop', description: 'Loop workflow.', schema_version: 3, workflow_id: 'loop', version: 1, definition_revision: 1 },
      operations: [],
      connections: [{ source_operation: 1, source_port: 'files', target_operation: 3, target_port: 'input:items' }],
      subgraphs: [subgraph],
      for_each_calls: [forEachCallWithUnknownField],
    };
    const hydrated = workflowToCanvas(workflow, { operations: [] } as never);
    expect(hydrated.nodes.find((node) => node.kind === 'for_each')).toMatchObject({
      x: 720,
      y: 320,
      dynamicPorts: {
        inputs: [
          { id: 'input:items', schema: { type: 'array', items: { type: 'string' } } },
          { id: 'input:delimiter', schema: { type: 'string' } },
        ],
        outputs: [
          { id: 'output:table', label: 'Current table', schema: { type: 'table' } },
        ],
      },
    });
    const saved = canvasWorkflow(hydrated.nodes, hydrated.edges, { operations: [] } as never, 1, {}, 1, hydrated.structures);
    expect(hydrated.nodes.find((node) => node.kind === 'for_each')?.forEachCall)
      .not.toHaveProperty('max_output_bytes');
    expect(saved.for_each_calls).toEqual([{
      id: 3, subgraph_id: 'loop_body', version: 1, max_iterations: 10,
      max_work_items: 100, empty_input_policy: 'fail',
      position: { x: 720, y: 320 },
    }]);
    expect(saved.subgraphs).toEqual(workflow.subgraphs);
    expect(saved.connections).toEqual(workflow.connections);
  });

  it('hydrates For each labels and static input metadata from its semantic capability', () => {
    const capabilities = {
      operations: [{
        kind: 'operation',
        canonical_id: 'streamfind.controls.for_each',
        label: 'For each from ontology',
        definition: 'Ontology definition for iteration.',
        module_label: 'Controls from ontology',
        interface: { invocation_model: 'workflow_construct', guidance: 'Ontology usage instructions.' },
        input_ports: [{
          id: 'input:items', label: 'Ontology items label',
          description: 'Ontology items definition.', direction: 'input',
          schema: { type: 'array', items: { type: 'json' } },
        }],
        parameters: [],
      }],
    } as never;
    const workflow: WorkflowDefinition = {
      metadata: { name: 'Loop', description: 'Loop workflow.', schema_version: 3,
        workflow_id: 'loop', version: 1, definition_revision: 1 },
      operations: [],
      connections: [],
      subgraphs: [{ id: 'loop_body', version: 1, inputs: [], outputs: [], operations: [], connections: [] }],
      for_each_calls: [{
        id: 3, subgraph_id: 'loop_body', version: 1, max_iterations: 10,
        max_work_items: 100, empty_input_policy: 'fail',
      }],
    };

    const node = workflowToCanvas(workflow, capabilities).nodes[0];
    expect(node).toMatchObject({
      title: 'For each from ontology',
      description: 'Ontology definition for iteration.',
      capabilityId: 'streamfind.controls.for_each',
      dynamicPorts: { inputs: [{
        id: 'input:items', label: 'Ontology items label',
        description: 'Ontology items definition.',
      }] },
    });
  });

  it('saves moved Loop inputs and Loop outputs boundary positions in the subgraph', () => {
    const definition = {
      id: 'loop_body',
      version: 1,
      inputs: [],
      outputs: [],
      operations: [],
      connections: [],
      input_node_position: { x: 80, y: 180 },
      output_node_position: { x: 1060, y: 180 },
    };
    const boundaries = [
      { id: LOOP_INPUT_NODE_ID, kind: 'subgraph_input', x: 128, y: 244 },
      { id: LOOP_OUTPUT_NODE_ID, kind: 'subgraph_output', x: 944, y: 428 },
    ] as never;

    const saved = collectForEachBodyDefinition(
      definition as never,
      boundaries,
      [],
      { operations: [] } as never,
      1,
    );

    expect(saved).toMatchObject({
      input_node_position: { x: 128, y: 244 },
      output_node_position: { x: 944, y: 428 },
    });
  });

  it('starts a new for-each node with no result outputs', () => {
    expect(forEachNodePorts(undefined).outputs).toEqual([]);
  });

  it('round-trips If execution outputs and explicit main-canvas execution wires', () => {
    const capabilities = {
      operations: [
        { canonical_id: 'streamfind.controls.if', label: 'If from ontology',
          definition: 'Route execution based on a Boolean condition.',
          interface: { invocation_model: 'workflow_construct' },
          input_ports: [{ id: 'condition', label: 'Condition', direction: 'input',
            schema: { type: 'boolean' } }],
          output_ports: [
            { id: 'true', label: 'True', direction: 'output', schema: { type: 'execution' } },
            { id: 'false', label: 'False', direction: 'output', schema: { type: 'execution' } },
          ], parameters: [] },
        { canonical_id: 'test.boolean_source', label: 'Boolean source', parameters: [],
          output_ports: [{ id: 'condition', label: 'Condition', schema: { type: 'boolean' } }] },
        { canonical_id: 'test.write_csv', label: 'Write CSV', parameters: [], input_ports: [] },
        { canonical_id: 'test.fail', label: 'Fail workflow', parameters: [], input_ports: [] },
      ],
    } as never;
    const workflow: WorkflowDefinition = {
      metadata: { name: 'Conditional', description: 'Conditional workflow.', schema_version: 3,
        workflow_id: 'conditional', version: 1, definition_revision: 1 },
      operations: [
        { id: 1, operation: 'test.boolean_source', parameters: {} },
        { id: 3, operation: 'test.write_csv', parameters: {} },
        { id: 4, operation: 'test.fail', parameters: {} },
      ],
      connections: [],
      conditional_calls: [{ id: 2,
        condition: { source_operation: 1, source_port: 'condition' },
        position: { x: 420, y: 180 } }],
      control_connections: [
        { source_operation: 2, source_port: 'true', target_operation: 3, target_port: 'execution' },
        { source_operation: 2, source_port: 'false', target_operation: 4, target_port: 'execution' },
      ],
    };

    const hydrated = workflowToCanvas(workflow, capabilities);
    expect(hydrated.nodes.find((node) => node.kind === 'if')).toMatchObject({
      title: 'If from ontology', capabilityId: 'streamfind.controls.if',
      x: 420, y: 180,
    });
    expect(hydrated.edges).toContainEqual(expect.objectContaining({
      source: '1', sourcePort: 'condition', target: '2', targetPort: 'input:condition',
    }));
    expect(hydrated.edges.filter((edge) => edge.kind === 'control')).toHaveLength(2);
    expect(ifNodePorts(capabilities)).toMatchObject({
      inputs: [{ id: 'input:condition', schema: { type: 'boolean' } }],
      outputs: [{ id: 'true', schema: { type: 'execution' } }, { id: 'false', schema: { type: 'execution' } }],
    });

    const saved = canvasWorkflow(hydrated.nodes, hydrated.edges, capabilities, 1, {}, 1, hydrated.structures);
    expect(saved.conditional_calls).toEqual(workflow.conditional_calls);
    expect(saved.connections).toEqual(workflow.connections);
    expect(saved.control_connections).toEqual(workflow.control_connections);
    expect(saved.subgraphs).toBeUndefined();
  });

  it('accepts typed arrays on Items and carries the connected item type into the body', () => {
    const itemsContract = {
      id: 'input:items', label: 'Items', direction: 'input',
      semantic_contract: 'any_array',
      schema: { type: 'array', items: { type: 'json' }, 'x-streamfind-allow-any-array': true },
    };
    const capabilities = {
      operations: [{
        interface: { invocation_model: 'workflow_construct' },
        input_ports: [itemsContract],
      }],
    } as never;
    const source = {
      id: 'selected_paths_result', label: 'Mass Spec Paths', typeKey: 'structured_value',
      semanticContract: 'selected_paths_result',
      schema: { type: 'array', items: { type: 'string' } },
    } as never;
    const target = forEachNodePorts({
      id: 'loop_body', version: 1,
      inputs: [{ id: 'item', schema: { type: 'string' }, targets: [] }],
      outputs: [], operations: [], connections: [],
    }, capabilities).inputs[0];

    expect(target.schema?.items).toEqual({ type: 'string' });
    expect(target.schema?.['x-streamfind-allow-any-array']).toBe(true);
    expect(portMatchesPort(source, target as never)).toBe(true);
  });

  it('uses the connected operation output label instead of stale loop output metadata', () => {
    const subgraph = {
      id: 'labelled_body',
      version: 1,
      inputs: [{ id: 'item', schema: { type: 'string' }, targets: [] }],
      outputs: [{
        id: 'row_value',
        schema: { type: 'json' },
        source_operation: 11,
        source_port: 'record',
        pref_label: 'First record from last item',
        definition: 'Stale descriptor text.',
      }],
      operations: [{
        id: 11,
        operation: 'streamfind.converters.table_row_to_record',
        parameters: { row_index: 0 },
      }],
      connections: [],
    };
    const capabilities = {
      operations: [{
        plugin: 'core',
        canonical_id: 'streamfind.converters.table_row_to_record',
        output_ports: [{ id: 'record', label: 'Row data', schema: { type: 'json' } }],
        parameters: [
          { name: 'row_index', schema: { type: 'integer' } },
          { name: 'pref_label', output_context_kind: 'label', schema: { type: 'string' }, default: 'value' },
          { name: 'definition', output_context_kind: 'definition', schema: { type: 'string' }, default: '' },
        ],
      }],
    } as never;
    expect(forEachNodePorts(subgraph as never, capabilities).outputs[0]).toMatchObject({
      label: 'value',
    });
    expect(forEachNodePorts(subgraph as never, capabilities).outputs[0].description).toBeUndefined();
  });

  it('keeps undo and redo history for canvas snapshots', () => {
    const first = { nodes: [], edges: [] };
    const second = { nodes: [{ id: 'operation-1' }], edges: [] } as never;
    const initial = { past: [], future: [], current: '' };
    const recorded = recordCanvasHistory(recordCanvasHistory(initial, first), second);
    const undone = undoCanvasHistory(recorded);
    expect(undone?.snapshot).toEqual(first);
    expect(redoCanvasHistory(undone!.history)?.snapshot).toEqual(second);
  });
});
