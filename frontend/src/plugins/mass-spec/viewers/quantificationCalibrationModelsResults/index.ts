import { QuantifySamplesViewer } from '../../QuantifySamplesViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.quantification_calibration_models_result.quantification_viewer',
  viewerId: 'mass-spec.quantification-calibration-models-result.quantification-viewer',
  name: 'Quantification calibration models viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#quantification_calibration_models_result',
  component: QuantifySamplesViewer,
});
