import { frontendPluginRegistry, type FrontendPluginRegistry } from '../../framework/plugins/FrontendPluginRegistry';
import { FRONTEND_PLUGIN_API_VERSION, type FrontendPlugin } from '../../framework/plugins/pluginTypes';
import { GenericTableViewer } from './artifact-viewers/GenericTableViewer';
import { NumericArrayPlotViewer, NUMERIC_ARRAY_CONTRACTS, isNumericArrayArtifact } from './artifact-viewers/NumericArrayPlotViewer';
import './artifact-viewers/NumericArrayPlotViewer.css';

export const coreFrontendPlugin: FrontendPlugin = {
  manifest: {
    schemaVersion: 1,
    kind: 'viewer',
    id: 'native.viewer.core',
    name: 'streamfind core viewers',
    version: '1.0.0',
    apiVersion: FRONTEND_PLUGIN_API_VERSION,
    artifactContracts: ['https://streamfind.dev/catalogue/core#table', ...NUMERIC_ARRAY_CONTRACTS],
    artifactRepresentations: ['table', 'json'],
    plugins: ['streamfind'],
    capabilities: ['artifact-viewers'],
  },
  setup(api) {
    api.registerViewer({
      id: 'core.table',
      label: 'Table renderer',
      accepts: [],
      representations: ['table'],
      component: GenericTableViewer,
    });
    api.registerViewer({
      id: 'core.numeric-array-plot',
      label: 'Numeric arrays plot',
      accepts: [...NUMERIC_ARRAY_CONTRACTS],
      representations: ['json'],
      matchesArtifact: isNumericArrayArtifact,
      component: NumericArrayPlotViewer,
    });
  },
};

export function registerCoreFrontendPlugin(registry: FrontendPluginRegistry = frontendPluginRegistry): void {
  if (registry.has(coreFrontendPlugin.manifest.id)) return;
  registry.register(coreFrontendPlugin);
}
