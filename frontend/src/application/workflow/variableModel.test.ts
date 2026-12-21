import { describe, expect, it } from 'vitest';
import type { BackendCapability, WorkflowDefinition } from '../../framework/backend/protocol';
import { declaredVariables, newVariableName } from './variableModel';

const capability = (id: string, action: string, type: string) => ({
  canonical_id: id, variable_action: action,
  output_ports: [{ id: 'value', semantic_contract: type, schema: { type } }],
}) as BackendCapability;

describe('workflow variables', () => {
  it('lists declarations across the workflow by type and reserves names across types', () => {
    const capabilities = [capability('real', 'create', 'real'), capability('array', 'create', 'array'),
      capability('get', 'get', 'real')];
    const workflow = {
      operations: [{ operation: 'real', parameters: { name: 'length' } },
        { operation: 'get', parameters: { name: 'unused' } }],
      subgraphs: [{ operations: [{ operation: 'array', parameters: { name: 'variable' } }] }],
    } as unknown as WorkflowDefinition;
    expect(declaredVariables(workflow, capabilities, capabilities[0])).toEqual(['length']);
    expect(declaredVariables(workflow, capabilities)).toEqual(['length', 'variable']);
    expect(newVariableName(declaredVariables(workflow, capabilities))).toBe('variable_2');
  });
});
