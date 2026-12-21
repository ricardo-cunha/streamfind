import type { BackendCapability } from '../../framework/backend/protocol';
import type { CanvasNode } from './workflowModel';

export type NodeRole = 'operation' | 'input' | 'output' | 'variable-read' | 'variable-write' | 'variable-create' |
  'control' | 'function' | 'boundary-input' | 'boundary-output' | 'conversion' | 'validation';

export const nodeRoleLegend: { role: NodeRole; label: string; icon: string }[] = [
  { role: 'operation', label: 'Operation', icon: 'fa-gears' },
  { role: 'input', label: 'Workflow input / import', icon: 'fa-right-to-bracket' },
  { role: 'output', label: 'Export', icon: 'fa-right-from-bracket' },
  { role: 'variable-create', label: 'Create variable', icon: 'fa-plus' },
  { role: 'variable-read', label: 'Read variable', icon: 'fa-arrow-up-from-bracket' },
  { role: 'variable-write', label: 'Write variable', icon: 'fa-arrow-down-to-bracket' },
  { role: 'control', label: 'Control flow', icon: 'fa-code-branch' },
  { role: 'function', label: 'Workflow function', icon: 'fa-layer-group' },
  { role: 'boundary-input', label: 'Subgraph input', icon: 'fa-right-to-bracket' },
  { role: 'boundary-output', label: 'Subgraph output', icon: 'fa-right-from-bracket' },
  { role: 'conversion', label: 'Conversion', icon: 'fa-arrows-rotate' },
  { role: 'validation', label: 'Validation', icon: 'fa-shield-halved' },
];

export function nodeRole(node: Pick<CanvasNode, 'kind'>, capability?: BackendCapability): NodeRole {
  if (node.kind === 'subgraph_call') return 'function';
  if (node.kind === 'subgraph_input') return 'boundary-input';
  if (node.kind === 'subgraph_output') return 'boundary-output';
  if (node.kind === 'for_each' || node.kind === 'if') return 'control';
  const role = capability?.operation_role;
  if (role === 'variable') {
    if (capability?.variable_action === 'create') return 'variable-create';
    if (capability?.execution_effect === 'workflow_state_read') return 'variable-read';
    if (capability?.execution_effect === 'workflow_state_write') return 'variable-write';
  }
  if (role === 'input' || role === 'output' || role === 'control' ||
      role === 'conversion' || role === 'validation') return role;
  return 'operation';
}

export function nodeRoleInfo(role: NodeRole) {
  return nodeRoleLegend.find((entry) => entry.role === role)!;
}

export const nodeRoleShortLabels: Record<NodeRole, string> = {
  operation: 'Operation', input: 'Input', output: 'Output',
  'variable-create': 'Variable · Create', 'variable-read': 'Variable · Get', 'variable-write': 'Variable · Set',
  control: 'Control flow', function: 'Function',
  'boundary-input': 'Boundary · In', 'boundary-output': 'Boundary · Out',
  conversion: 'Conversion', validation: 'Validation',
};

export function variableCaption(role: NodeRole, parameters?: Record<string, unknown>): string | undefined {
  if (role !== 'variable-read' && role !== 'variable-write' && role !== 'variable-create') return undefined;
  const name = parameters?.name;
  return typeof name === 'string' && name.trim() ? name.trim() : undefined;
}
