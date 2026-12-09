import { QuantifySamplesViewer } from '../../QuantifySamplesViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.mrm_quantification_result.quantification_viewer',
  viewerId: 'mass-spec.quantification-result.quantification-viewer',
  name: 'Quantification results viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#mrm_quantification_result',
  component: QuantifySamplesViewer,
});
