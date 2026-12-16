import type { BackendCapability, CapabilityPort } from '../../framework/backend/protocol';
import type { CanvasNode } from './workflowModel';

const executionPorts = (ports: CapabilityPort[] | undefined) =>
  (ports || []).filter((port) => port.schema?.type === 'execution');

export function canvasNodeCapability(
  node: CanvasNode,
  operations: BackendCapability[],
): BackendCapability | undefined {
  if (node.dynamicPorts && node.capabilityId) {
    const semanticCapability = operations.find((item) => item.canonical_id === node.capabilityId);
    if (semanticCapability) {
      return {
        ...semanticCapability,
        input_ports: [
          ...node.dynamicPorts.inputs.filter((port) => port.schema?.type !== 'execution'),
          ...executionPorts(semanticCapability.input_ports),
        ],
        output_ports: [
          ...node.dynamicPorts.outputs.filter((port) => port.schema?.type !== 'execution'),
          ...executionPorts(semanticCapability.output_ports),
        ],
        canvas: {
          node_kind: 'operation',
          outputs_to_canvas: true,
          input_ports: node.dynamicPorts.inputs,
        },
      };
    }
  }
  if (!node.dynamicPorts)
    return node.capabilityId ? operations.find((item) => item.canonical_id === node.capabilityId) : undefined;

  const inputs = node.dynamicPorts.inputs;
  const outputs = node.dynamicPorts.outputs;
  return {
    asset_id: node.capabilityId || node.kind,
    canonical_id: node.capabilityId || `streamfind.workflow.${node.kind}`,
    plugin: 'streamfind',
    label: node.title,
    definition: node.description,
    module_id: node.kind === 'for_each' ? 'controls' : 'streamfind.controls',
    kind: 'operation',
    interface: { category: node.kind === 'for_each' ? 'workflow-control' : 'workflow-boundary', guidance: node.description },
    parameters: [],
    result: {},
    effects: {},
    input_ports: inputs,
    output_ports: outputs,
    canvas: { node_kind: 'operation', outputs_to_canvas: true, input_ports: inputs },
  } as BackendCapability;
}
