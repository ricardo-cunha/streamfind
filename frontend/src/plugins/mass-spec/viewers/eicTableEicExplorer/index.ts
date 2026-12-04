import { EicTableViewer } from '../../EicTableViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.eic_result.eic_result_explorer',
  viewerId: 'mass-spec.eic-result.eic-result-explorer',
  name: 'EIC viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#eic_result',
  component: EicTableViewer,
});
