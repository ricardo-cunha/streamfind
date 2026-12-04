import { TicTableViewer } from '../../TicTableViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.tic_result.tic_result_explorer',
  viewerId: 'mass-spec.tic-result.tic-result-explorer',
  name: 'TIC viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#tic_result',
  component: TicTableViewer,
});
