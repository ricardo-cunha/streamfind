import { describe, expect, it } from 'vitest';
import type { BackendCapability } from '../../framework/backend/protocol';
import { nodeProviderCaption } from './NodeIdentity';

describe('node provider caption', () => {
  it('uses the short ontology labels for the canvas', () => {
    const capability = {
      plugin: 'mass_spec',
      plugin_label: 'Mass spectrometry',
      plugin_short_label: 'MassSpec',
      module_id: 'mass_spec.nta',
      module_label: 'MassSpec NTA module',
      module_short_label: 'NTA',
    } as BackendCapability;
    expect(nodeProviderCaption(capability)).toBe('MassSpec - NTA');
  });

  it('avoids repeating the provider and uses identifiers when short labels are absent', () => {
    expect(nodeProviderCaption({ plugin: 'Core', plugin_short_label: 'Core', module_short_label: 'core' } as BackendCapability))
      .toBe('Core');
    expect(nodeProviderCaption({ plugin: 'example', module_id: 'example.analysis', module_label: 'Example analysis module' } as BackendCapability))
      .toBe('example - analysis');
  });
});
