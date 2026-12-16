import type {
  CapabilityPort,
  ServiceCapabilities,
  WorkflowConnectionDefinition,
  WorkflowConditionalCallDefinition,
  WorkflowControlConnectionDefinition,
  WorkflowDefinition,
  WorkflowForEachCallDefinition,
  WorkflowOperationDefinition,
  WorkflowSubgraphDefinition,
} from '../../framework/backend/protocol';
import { nodePorts, outputPortPresentation } from './portModel';
import { uiParameters, wireParameters } from './parameterModel';

export const LOOP_INPUT_NODE_ID = '__for_each_input__';
export const LOOP_OUTPUT_NODE_ID = '__for_each_output__';

export type CanvasNodeKind = 'project' | 'operation' | 'method' | 'extract' | 'plot' |
  'for_each' | 'if' | 'subgraph_input' | 'subgraph_output';
export type CanvasNode = {
  id: string;
  kind: CanvasNodeKind;
  title: string;
  description: string;
  x: number;
  y: number;
  outputsToCanvas: boolean;
  parametersExpanded?: boolean;
  capabilityId?: string;
  projectEntry?: boolean;
  parameters?: Record<string, unknown>;
  executionState?: 'idle' | 'running' | 'completed' | 'failed';
  executionMessage?: string;
  dynamicPorts?: { inputs: CapabilityPort[]; outputs: CapabilityPort[] };
  forEachCall?: WorkflowForEachCallDefinition;
};
export type CanvasEdge = {
  id: string;
  source: string;
  sourcePort: string;
  target: string;
  targetPort: string;
  kind?: 'data' | 'control';
};
export type Point = { x: number; y: number };
export type Interaction = {
  type: 'node' | 'pan' | 'marquee';
  id?: string;
  selectedIds?: string[];
  origins?: Record<string, Point>;
  offsetX?: number;
  offsetY?: number;
  originX?: number;
  originY?: number;
  startX?: number;
  startY?: number;
};
export type ConnectionDraft = { source: string; sourcePort: string; point: Point };
export type CanvasLogLine = { id: number; timestamp: string; message: string; level: 'info' | 'success' | 'error' };
export type CanvasHistorySnapshot = { nodes: CanvasNode[]; edges: CanvasEdge[] };
export type CanvasWorkflowStructures = {
  subgraphs?: WorkflowSubgraphDefinition[];
};

export function ifNodePorts(
  capabilities?: ServiceCapabilities,
): { inputs: CapabilityPort[]; outputs: CapabilityPort[] } {
  const capability = capabilities?.operations.find((candidate) =>
    candidate.canonical_id === 'streamfind.controls.if');
  return {
    inputs: (capability?.input_ports || []).map((port) =>
      port.id === 'condition' ? { ...port, id: 'input:condition' } : port),
    outputs: capability?.output_ports || [],
  };
}

export function parameterSectionExpanded(
  node: CanvasNode,
  capabilities: ServiceCapabilities,
): boolean {
  if (node.parametersExpanded !== undefined) return node.parametersExpanded;
  if (node.projectEntry) return true;
  return capabilities.operations.find((capability) => capability.canonical_id === node.capabilityId)
    ?.parameters.some((parameter) => parameter.name === 'pref_label' || parameter.name === 'definition' ||
      parameter.name === 'meaning' || parameter.name.endsWith('_pref_label') ||
      parameter.name.endsWith('_definition') || parameter.name.endsWith('_meaning')) === true;
}

export function forEachNodePorts(
  subgraph: WorkflowSubgraphDefinition | undefined,
  capabilities?: ServiceCapabilities,
): { inputs: CapabilityPort[]; outputs: CapabilityPort[] } {
  const item = subgraph?.inputs.find((input) => input.id === 'item');
  const itemSchema = item?.schema || { type: 'json' };
  const itemsContract = capabilities?.operations.find((capability) =>
    capability.canonical_id === 'streamfind.controls.for_each')?.input_ports?.find((port) =>
    port.id === 'input:items');
  const itemPortSchema = {
    ...(itemsContract?.schema || {}),
    type: 'array',
    items: itemSchema,
    'x-streamfind-allow-any-array': true,
  };
  return {
    inputs: [
      {
        ...(itemsContract || {}),
        label: itemsContract?.label || 'Items',
        id: 'input:items', direction: 'input', required: true,
        schema: itemPortSchema,
      },
      ...(subgraph?.inputs || [])
        .filter((input) => !['item', 'index', 'key'].includes(input.id))
        .map((input) => ({ id: `input:${input.id}`, label: input.pref_label || input.id,
          description: input.definition, direction: 'input' as const,
          required: true, schema: input.schema })),
    ],
    outputs: (subgraph?.outputs || []).map((output) => {
      const sourceOperation = subgraph?.operations.find((operation) =>
        operation.id === output.source_operation);
      const sourceCapability = capabilities?.operations.find((candidate) =>
        candidate.canonical_id === sourceOperation?.operation);
      const sourcePort = sourceCapability
        ? nodePorts(sourceCapability).outputs.find((port) => port.id === output.source_port)
        : undefined;
      const presentation = sourcePort && sourceCapability
        ? outputPortPresentation(sourceCapability, sourcePort,
          uiParameters(sourceCapability, sourceOperation?.parameters || {}))
        : undefined;
      return {
        id: `output:${output.id}`,
        label: sourcePort ? presentation?.label || sourcePort.label : output.pref_label || output.id,
        description: sourcePort ? presentation?.description : output.definition,
        direction: 'output' as const,
        schema: output.schema,
      };
    }),
  };
}
export type CanvasHistoryState = {
  past: CanvasHistorySnapshot[];
  future: CanvasHistorySnapshot[];
  current: string;
};

export function canvasSnapshotFingerprint(snapshot: CanvasHistorySnapshot): string {
  return JSON.stringify(snapshot);
}

export function canvasSnapshotFromFingerprint(fingerprint: string): CanvasHistorySnapshot {
  return JSON.parse(fingerprint) as CanvasHistorySnapshot;
}

export function recordCanvasHistory(state: CanvasHistoryState, snapshot: CanvasHistorySnapshot): CanvasHistoryState {
  const fingerprint = canvasSnapshotFingerprint(snapshot);
  if (!state.current || state.current === fingerprint) return { ...state, current: fingerprint };
  return {
    past: [...state.past.slice(-49), canvasSnapshotFromFingerprint(state.current)],
    future: [],
    current: fingerprint,
  };
}

export function undoCanvasHistory(
  state: CanvasHistoryState,
): { history: CanvasHistoryState; snapshot: CanvasHistorySnapshot } | null {
  if (!state.past.length) return null;
  const snapshot = state.past.at(-1) as CanvasHistorySnapshot;
  return {
    history: {
      past: state.past.slice(0, -1),
      future: [...state.future, canvasSnapshotFromFingerprint(state.current)],
      current: canvasSnapshotFingerprint(snapshot),
    },
    snapshot,
  };
}

export function redoCanvasHistory(
  state: CanvasHistoryState,
): { history: CanvasHistoryState; snapshot: CanvasHistorySnapshot } | null {
  if (!state.future.length) return null;
  const snapshot = state.future.at(-1) as CanvasHistorySnapshot;
  return {
    history: {
      past: [...state.past, canvasSnapshotFromFingerprint(state.current)],
      future: state.future.slice(0, -1),
      current: canvasSnapshotFingerprint(snapshot),
    },
    snapshot,
  };
}

export function canvasWorkflow(
  nodes: CanvasNode[],
  edges: CanvasEdge[],
  capabilities: ServiceCapabilities,
  revision: number,
  metadata: Partial<WorkflowDefinition['metadata']> = {},
  definitionRevision = revision,
  structures: CanvasWorkflowStructures = {},
): WorkflowDefinition {
  const operations: WorkflowOperationDefinition[] = nodes
    .filter((node) => node.capabilityId && node.kind !== 'for_each' &&
      node.kind !== 'if' &&
      node.kind !== 'subgraph_input' && node.kind !== 'subgraph_output')
    .map((node) => ({
      id: Number(node.id),
      operation: node.capabilityId as string,
      inputs: {},
      parameters: wireParameters(
        capabilities.operations.find((capability) => capability.canonical_id === node.capabilityId),
        node.parameters || {},
      ),
      position: { x: node.x, y: node.y },
      parameters_expanded: parameterSectionExpanded(node, capabilities),
    }));
  const forEachCalls = nodes
    .filter((node) => node.kind === 'for_each' && node.forEachCall)
    .map((node) => {
      const call = node.forEachCall!;
      return {
        id: Number(node.id),
        subgraph_id: call.subgraph_id,
        version: call.version,
        max_iterations: call.max_iterations,
        max_work_items: call.max_work_items,
        empty_input_policy: call.empty_input_policy,
        ...(call.key_field !== undefined ? { key_field: call.key_field } : {}),
        ...(call.key_values !== undefined ? { key_values: call.key_values } : {}),
        position: { x: node.x, y: node.y },
      };
    });
  const conditionalNodes = nodes.filter((node) => node.kind === 'if');
  const conditionalCalls: WorkflowConditionalCallDefinition[] = conditionalNodes.flatMap((node) => {
    const condition = edges.find((edge) => edge.target === node.id && edge.targetPort === 'input:condition');
    return [{
      id: Number(node.id),
      condition: condition
        ? { source_operation: Number(condition.source), source_port: condition.sourcePort }
        : { source_operation: Number(node.id), source_port: '__unconnected_condition__' },
      position: { x: node.x, y: node.y },
    }];
  });
  const structuralNodeIds = new Set(conditionalNodes.map((node) => node.id));
  const connections = edges.filter((edge) => edge.kind !== 'control' &&
    !(structuralNodeIds.has(edge.target) && edge.targetPort === 'input:condition'))
    .map((edge) => ({
      source_operation: Number(edge.source),
      source_port: edge.sourcePort,
      target_operation: Number(edge.target),
      target_port: edge.targetPort,
    }));
  const referencedSubgraphs = new Set(forEachCalls.map((call) => `${call.subgraph_id}\n${call.version}`));
  const controlConnections: WorkflowControlConnectionDefinition[] = edges
    .filter((edge) => edge.kind === 'control')
    .map((edge) => ({
      source_operation: Number(edge.source),
      source_port: edge.sourcePort as WorkflowControlConnectionDefinition['source_port'],
      target_operation: Number(edge.target),
      target_port: 'execution',
    }));
  const subgraphs = (structures.subgraphs || []).filter((definition) =>
    referencedSubgraphs.has(`${definition.id}\n${definition.version}`),
  );
  return {
    metadata: {
      name: 'Untitled workflow',
      description: 'Describe the purpose of this workflow.',
      ...metadata,
      schema_version: 3,
      workflow_id: 'workflow',
      version: revision,
      definition_revision: definitionRevision,
    },
    operations,
    connections,
    ...(subgraphs.length ? { subgraphs } : {}),
    ...(conditionalCalls.length ? { conditional_calls: conditionalCalls } : {}),
    ...(controlConnections.length ? { control_connections: controlConnections } : {}),
    ...(forEachCalls.length ? { for_each_calls: forEachCalls } : {}),
  };
}

export function collectForEachBodyDefinition(
  definition: WorkflowSubgraphDefinition,
  nodes: CanvasNode[],
  edges: CanvasEdge[],
  capabilities: ServiceCapabilities,
  revision: number,
  metadata: Partial<WorkflowDefinition['metadata']> = {},
  definitionRevision = revision,
): WorkflowSubgraphDefinition {
  const bodyEdges = edges.filter((edge) => edge.source !== LOOP_INPUT_NODE_ID &&
    edge.target !== LOOP_OUTPUT_NODE_ID && edge.source !== LOOP_OUTPUT_NODE_ID &&
    edge.target !== LOOP_INPUT_NODE_ID);
  const body = canvasWorkflow(nodes.filter((node) => node.kind === 'operation'), bodyEdges,
    capabilities, revision, metadata, definitionRevision);
  const inputs = definition.inputs.map((input) => ({
    ...input,
    targets: edges.filter((edge) => edge.source === LOOP_INPUT_NODE_ID && edge.sourcePort === input.id)
      .map((edge) => ({ operation_id: Number(edge.target), target_port: edge.targetPort })),
  }));
  const outputs = definition.outputs.flatMap((output) => {
    const edge = edges.find((candidate) => candidate.target === LOOP_OUTPUT_NODE_ID &&
      candidate.targetPort === output.id);
    if (!edge) return [];
    const sourceNode = nodes.find((candidate) => candidate.id === edge.source);
    const sourceCapability = capabilities.operations.find((candidate) =>
      candidate.canonical_id === sourceNode?.capabilityId);
    const sourcePort = sourceNode
      ? nodePorts(sourceCapability).outputs.find((candidate) => candidate.id === edge.sourcePort)
      : undefined;
    if (!sourcePort?.schema) return [];
    const presentation = outputPortPresentation(sourceCapability, sourcePort,
      uiParameters(sourceCapability, sourceNode?.parameters || {}));
    return [{ ...output, schema: sourcePort.schema, pref_label: presentation.label,
      definition: presentation.description || '',
      source_operation: Number(edge.source), source_port: edge.sourcePort }];
  });
  const inputBoundary = nodes.find((node) => node.id === LOOP_INPUT_NODE_ID);
  const outputBoundary = nodes.find((node) => node.id === LOOP_OUTPUT_NODE_ID);
  return {
    ...definition,
    ...(inputBoundary ? { input_node_position: { x: inputBoundary.x, y: inputBoundary.y } } : {}),
    ...(outputBoundary ? { output_node_position: { x: outputBoundary.x, y: outputBoundary.y } } : {}),
    inputs,
    outputs,
    operations: body.operations,
    connections: body.connections,
    ...(body.control_connections ? { control_connections: body.control_connections } : {}),
  };
}

export function workflowToCanvas(
  workflow: WorkflowDefinition,
  capabilities: ServiceCapabilities,
): { nodes: CanvasNode[]; edges: CanvasEdge[]; structures: CanvasWorkflowStructures } {
  const operationNodes = workflow.operations.map((operation, index) => {
    const capability = capabilities.operations.find((item) => item.canonical_id === operation.operation);
    const position =
      operation.position && Number.isFinite(operation.position.x) && Number.isFinite(operation.position.y)
        ? operation.position
        : workflowLayout(index);
    return {
      id: String(operation.id),
      kind: 'operation' as const,
      title: capability?.label || operation.operation,
      description: capability?.definition || '',
      x: position.x,
      y: position.y,
      outputsToCanvas: true,
      capabilityId: operation.operation,
      projectEntry: capability?.project_entry === true,
      ...(operation.parameters_expanded !== undefined
        ? { parametersExpanded: operation.parameters_expanded } : {}),
      parameters: uiParameters(capability, operation.parameters),
      executionState: 'idle' as const,
    };
  });
  const loopNodes = (workflow.for_each_calls || []).map((call, index): CanvasNode => {
    const capability = capabilities.operations.find((candidate) =>
      candidate.canonical_id === 'streamfind.controls.for_each');
    const subgraph = (workflow.subgraphs || []).find(
      (candidate) => candidate.id === call.subgraph_id && candidate.version === call.version,
    );
    const dynamicPorts = forEachNodePorts(subgraph, capabilities);
    const position = call.position && Number.isFinite(call.position.x) && Number.isFinite(call.position.y)
      ? call.position : workflowLayout(workflow.operations.length + index);
    return {
      id: String(call.id), kind: 'for_each',
      title: capability?.label || capability?.canonical_id || 'for_each',
      description: capability?.definition || '',
      x: position.x, y: position.y, outputsToCanvas: true,
      ...(capability ? { capabilityId: capability.canonical_id } : {}),
      forEachCall: {
        id: call.id,
        subgraph_id: call.subgraph_id,
        version: call.version,
        max_iterations: call.max_iterations,
        max_work_items: call.max_work_items,
        empty_input_policy: call.empty_input_policy,
        ...(call.key_field !== undefined ? { key_field: call.key_field } : {}),
        ...(call.key_values !== undefined ? { key_values: call.key_values } : {}),
        ...(call.position ? { position: call.position } : {}),
      },
      dynamicPorts, executionState: 'idle',
    };
  });
  const conditionalNodes = (workflow.conditional_calls || []).map((call, index): CanvasNode => {
    const capability = capabilities.operations.find((candidate) =>
      candidate.canonical_id === 'streamfind.controls.if');
    const position = call.position && Number.isFinite(call.position.x) && Number.isFinite(call.position.y)
      ? call.position : workflowLayout(workflow.operations.length + loopNodes.length + index);
    return {
      id: String(call.id), kind: 'if' as const,
      title: capability?.label || capability?.canonical_id || 'if',
      description: capability?.definition || '',
      x: position.x, y: position.y, outputsToCanvas: true,
      ...(capability ? { capabilityId: capability.canonical_id } : {}),
      dynamicPorts: ifNodePorts(capabilities),
      executionState: 'idle' as const,
    };
  });
  const nodes = [...operationNodes, ...loopNodes, ...conditionalNodes];
  const edges = workflow.connections.map((connection) => ({
    id: `${connection.source_operation}-${connection.source_port}-${connection.target_operation}-${connection.target_port}`,
    source: String(connection.source_operation),
    sourcePort: connection.source_port,
    target: String(connection.target_operation),
    targetPort: connection.target_port,
  })).concat((workflow.conditional_calls || []).map((call) => ({
    id: `${call.condition.source_operation}-${call.condition.source_port}-${call.id}-input:condition`,
    source: String(call.condition.source_operation),
    sourcePort: call.condition.source_port,
    target: String(call.id),
    targetPort: 'input:condition',
  }))).concat((workflow.control_connections || []).map((connection) => ({
    id: `control-${connection.source_operation}-${connection.source_port}-${connection.target_operation}`,
    source: String(connection.source_operation),
    sourcePort: connection.source_port,
    target: String(connection.target_operation),
    targetPort: 'execution',
    kind: 'control' as const,
  })));
  return { nodes, edges, structures: { subgraphs: workflow.subgraphs || [] } };
}

export function workflowLayout(index: number): Point {
  return { x: 700 + (index % 3) * 420, y: 650 + Math.floor(index / 3) * 340 };
}

function canonicalWorkflowValue(value: unknown): unknown {
  if (Array.isArray(value)) return value.map(canonicalWorkflowValue);
  if (value && typeof value === 'object') {
    return Object.fromEntries(
      Object.entries(value as Record<string, unknown>)
        .sort(([left], [right]) => left.localeCompare(right))
        .map(([key, item]) => [key, canonicalWorkflowValue(item)]),
    );
  }
  return value;
}

export function workflowFingerprint(workflow: WorkflowDefinition): string {
  return JSON.stringify(
    canonicalWorkflowValue({
      schema_version: workflow.metadata.schema_version,
      workflow_id: workflow.metadata.workflow_id || 'workflow',
      operations: workflow.operations,
      connections: workflow.connections,
      subgraphs: workflow.subgraphs || [],
      for_each_calls: workflow.for_each_calls || [],
      conditional_calls: workflow.conditional_calls || [],
      control_connections: workflow.control_connections || [],
    }),
  );
}

export function nextCanvasNodeNumber(nodes: CanvasNode[]): number {
  const highestExistingId = Math.max(
    0,
    nodes.length,
    ...nodes.map((node) => {
      const match = /^(?:.*-)?(\d+)$/.exec(node.id);
      return match ? Number(match[1]) : 0;
    }),
  );
  return highestExistingId + 1;
}

export function canvasNodeNumbers(nodes: CanvasNode[], edges: CanvasEdge[]): Map<string, number> {
  const numberedNodes = nodes.filter((node) =>
    node.kind !== 'subgraph_input' && node.kind !== 'subgraph_output');
  const nodeIds = new Set(numberedNodes.map((node) => node.id));
  const nodeOrder = new Map(numberedNodes.map((node, index) => [node.id, index]));
  const incomingCount = new Map(numberedNodes.map((node) => [node.id, 0]));
  const outgoing = new Map(numberedNodes.map((node) => [node.id, [] as string[]]));

  for (const edge of edges) {
    if (!nodeIds.has(edge.source) || !nodeIds.has(edge.target)) continue;
    outgoing.get(edge.source)?.push(edge.target);
    incomingCount.set(edge.target, (incomingCount.get(edge.target) || 0) + 1);
  }

  const compareByAdditionOrder = (left: string, right: string) => {
    const leftId = /^(?:.*-)?(\d+)$/.exec(left);
    const rightId = /^(?:.*-)?(\d+)$/.exec(right);
    const leftNumber = leftId ? Number(leftId[1]) : Number.POSITIVE_INFINITY;
    const rightNumber = rightId ? Number(rightId[1]) : Number.POSITIVE_INFINITY;
    return leftNumber - rightNumber ||
      (nodeOrder.get(left) || 0) - (nodeOrder.get(right) || 0);
  };

  const ready = numberedNodes
    .filter((node) => incomingCount.get(node.id) === 0)
    .map((node) => node.id)
    .sort(compareByAdditionOrder);
  const orderedIds: string[] = [];
  while (ready.length) {
    const id = ready.shift() as string;
    orderedIds.push(id);
    for (const target of outgoing.get(id) || []) {
      const remaining = (incomingCount.get(target) || 0) - 1;
      incomingCount.set(target, remaining);
      if (remaining === 0) {
        ready.push(target);
        ready.sort(compareByAdditionOrder);
      }
    }
  }

  // Keep the canvas readable even while the user is editing an invalid cyclic graph.
  const orderedSet = new Set(orderedIds);
  orderedIds.push(...numberedNodes
    .map((node) => node.id)
    .filter((id) => !orderedSet.has(id))
    .sort(compareByAdditionOrder));

  return new Map(orderedIds.map((id, index) => [id, index + 1]));
}

export function connectionOrderMarkerPosition(
  from: Point,
  to: Point,
  order: number,
  count: number,
): Point {
  const bend = Math.max(70, Math.abs(to.x - from.x) * 0.45);
  // Place the badge on the same cubic curve used to draw the connection.
  const t = 0.5 + Math.max(-0.2, Math.min(0.2, (order - (count + 1) / 2) * 0.035));
  const u = 1 - t;
  return {
    x: u ** 3 * from.x + 3 * u ** 2 * t * (from.x + bend) +
      3 * u * t ** 2 * (to.x - bend) + t ** 3 * to.x,
    y: u ** 3 * from.y + 3 * u ** 2 * t * from.y +
      3 * u * t ** 2 * to.y + t ** 3 * to.y,
  };
}
