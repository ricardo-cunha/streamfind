import { describe, expect, it } from 'vitest';
import { capabilityTemplates, operationDeckDensity } from './capabilityModel';

describe('workflow capability model', () => {
  it('projects backend operation capabilities into node templates', () => {
    const templates = capabilityTemplates({
      operations: [
        {
          kind: 'operation',
          canonical_id: 'sf:operation',
          label: 'operation',
          definition: 'Runs an operation.',
          project_entry: true,
          plugin: 'core',
          plugin_label: 'StreamFind',
          module_id: 'core',
          module_label: 'Core operations',
        },
      ],
    } as never);
    expect(templates[0]).toMatchObject({
      id: 'sf:operation',
      capabilityId: 'sf:operation',
      projectEntry: true,
      pluginLabel: 'StreamFind',
      moduleLabel: 'Core operations',
    });
  });

  it('classifies operation deck density deterministically', () => {
    expect(operationDeckDensity('Short', 'short')).toBe('regular');
    expect(operationDeckDensity('A'.repeat(40), 'short')).toBe('dense');
  });
});
