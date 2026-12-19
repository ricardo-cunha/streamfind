import { describe, expect, it } from 'vitest';
import { FrontendPluginRegistry } from '../../framework/plugins/FrontendPluginRegistry';
import { ViewerRegistry } from '../../framework/viewers/viewerTypes';
import { registerCoreFrontendPlugin } from './index';

describe('core frontend plugin', () => {
  it('registers the generic table viewer', () => {
    const viewers = new ViewerRegistry();
    const registry = new FrontendPluginRegistry(viewers);

    registerCoreFrontendPlugin(registry);

    expect(registry.ids()).toEqual(['native.viewer.core']);
    expect(viewers.get('core.table')?.label).toBe('Table renderer');
    expect(viewers.get('core.numeric-array-plot')?.label).toBe('Numeric arrays plot');
    expect(registry.compatibleArtifactViewers('streamfind', { semanticType: 'real_array', representation: 'json' })
      .map((viewer) => viewer.id)).toContain('core.numeric-array-plot');
    expect(viewers.resolve({ semanticType: 'sf:features_result', representation: 'table' })?.id).toBe('core.table');
  });

  it('offers the plot for published paired-array contracts with numeric array metadata', () => {
    const registry = new FrontendPluginRegistry(new ViewerRegistry());
    registerCoreFrontendPlugin(registry);
    for (const semanticType of ['x_values', 'y_values', 'source_rows']) {
      const artifact = { shape: 'array', dimensions: [3749], element_type: semanticType === 'source_rows' ? 'int64' : 'float64' };
      expect(registry.compatibleArtifactViewers('streamfind', { semanticType, representation: 'json', artifact })
        .map((viewer) => viewer.id)).toContain('core.numeric-array-plot');
    }
    expect(registry.compatibleArtifactViewers('streamfind', {
      semanticType: 'real_matrix', representation: 'json',
      artifact: { shape: 'array', dimensions: [2, 3749], element_type: 'float64' },
    })).toHaveLength(0);
  });
});

