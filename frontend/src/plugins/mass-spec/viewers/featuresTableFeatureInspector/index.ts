import { FeatureInspector } from '../../FeatureInspector';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.features_result.feature_inspector',
  viewerId: 'mass-spec.features-result.feature-inspector',
  name: 'Mass-spec feature inspector',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#features_result',
  component: FeatureInspector,
});
