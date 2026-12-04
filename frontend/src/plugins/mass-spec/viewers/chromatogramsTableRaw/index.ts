import { ChromatogramsTableViewer } from '../../ChromatogramsTableViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.chromatograms_result.chromatograms_result_viewer',
  viewerId: 'mass-spec.chromatograms-result.chromatograms-result-viewer',
  name: 'Raw chromatograms viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#chromatograms_result',
  component: ChromatogramsTableViewer,
});
