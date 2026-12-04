import { SuspectsExplorer } from '../../SuspectsExplorer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.suspects_result.suspects_explorer',
  viewerId: 'mass-spec.suspects-result.suspects-explorer',
  name: 'Suspects explorer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#suspects_result',
  component: SuspectsExplorer,
});
