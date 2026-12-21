import { describe, expect, it } from 'vitest';
import type { BackendCapability } from '../../framework/backend/protocol';
import { nodeRole, nodeRoleInfo, nodeRoleLegend, variableCaption } from './nodePresentation';

function capability(operation_role: string, execution_effect = 'pure'): BackendCapability {
  return { operation_role, interface: { category: 'domain-category' }, execution_effect } as BackendCapability;
}

describe('node presentation', () => {
  it('uses structural node kinds for controls and boundaries', () => {
    expect(nodeRole({ kind: 'for_each' })).toBe('control');
    expect(nodeRole({ kind: 'if' })).toBe('control');
    expect(nodeRole({ kind: 'subgraph_call' })).toBe('function');
    expect(nodeRole({ kind: 'subgraph_input' })).toBe('boundary-input');
    expect(nodeRole({ kind: 'subgraph_output' })).toBe('boundary-output');
  });

  it('uses semantic categories and state effects for operations, including plugins', () => {
    const operation = { kind: 'operation' } as const;
    expect(nodeRole(operation, capability('variable', 'workflow_state_read'))).toBe('variable-read');
    expect(nodeRole(operation, { ...capability('variable', 'workflow_state_write'), variable_action: 'create' })).toBe('variable-create');
    expect(nodeRole(operation, capability('variable', 'workflow_state_write'))).toBe('variable-write');
    expect(nodeRole(operation, capability('input'))).toBe('input');
    expect(nodeRole(operation, capability('output'))).toBe('output');
    expect(nodeRole(operation, capability('conversion'))).toBe('conversion');
    expect(nodeRole(operation, capability('validation'))).toBe('validation');
    expect(nodeRole(operation, capability('control'))).toBe('control');
    expect(nodeRole(operation, capability('unknown'))).toBe('operation');
    expect(nodeRole(operation)).toBe('operation');
  });

  it('shows configured variable names and provides a legend entry for each role', () => {
    expect(variableCaption('variable-read', { name: ' combined_table ' })).toBe('combined_table');
    expect(variableCaption('operation', { name: 'unused' })).toBeUndefined();
    expect(variableCaption('variable-write', { name: '' })).toBeUndefined();
    for (const entry of nodeRoleLegend) expect(nodeRoleInfo(entry.role)).toBe(entry);
  });
});
