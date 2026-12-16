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
          plugin_label: 'streamfind',
          module_id: 'core',
          module_label: 'Core operations',
        },
      ],
    } as never);
    expect(templates[0]).toMatchObject({
      id: 'sf:operation',
      capabilityId: 'sf:operation',
      projectEntry: true,
      pluginLabel: 'streamfind',
      moduleLabel: 'Core operations',
    });
  });

  it('uses the semantic workflow construct contract for the For each template', () => {
    const templates = capabilityTemplates({
      operations: [{
        kind: 'operation',
        canonical_id: 'streamfind.controls.for_each',
        label: 'For each ontology label',
        definition: 'Ontology definition.',
        plugin: 'streamfind',
        plugin_label: 'streamfind',
        module_id: 'streamfind.controls',
        module_label: 'Controls ontology label',
        interface: { invocation_model: 'workflow_construct', guidance: 'Ontology usage guidance.' },
        executable: false,
      }],
    } as never);

    expect(templates).toEqual([expect.objectContaining({
      id: 'streamfind.controls.for_each',
      kind: 'for_each',
      title: 'For each ontology label',
      description: 'Ontology definition.',
      capabilityId: 'streamfind.controls.for_each',
      moduleLabel: 'Controls ontology label',
    })]);
  });

  it('uses the semantic workflow construct contract for the For each template', () => {
    const templates = capabilityTemplates({
      operations: [{
        kind: 'operation',
        canonical_id: 'streamfind.controls.for_each',
        label: 'For each ontology label',
        definition: 'Ontology definition.',
        plugin: 'streamfind',
        plugin_label: 'streamfind',
        module_id: 'streamfind.controls',
        module_label: 'Controls ontology label',
        interface: { invocation_model: 'workflow_construct', guidance: 'Ontology usage guidance.' },
        executable: false,
      }],
    } as never);

    expect(templates).toEqual([expect.objectContaining({
      id: 'streamfind.controls.for_each',
      kind: 'for_each',
      title: 'For each ontology label',
      description: 'Ontology definition.',
      capabilityId: 'streamfind.controls.for_each',
      moduleLabel: 'Controls ontology label',
    })]);
  });

  it('classifies operation deck density deterministically', () => {
    expect(operationDeckDensity('Short', 'short')).toBe('regular');
    expect(operationDeckDensity('A'.repeat(40), 'short')).toBe('dense');
  });
});
