import { QuantifySamplesViewer } from '../../QuantifySamplesViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.mrm_calibration_models_result.mrm_calibration',
  viewerId: 'mass-spec.calibration-models-result.calibration-model-viewer',
  name: 'MRM calibration models viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#mrm_calibration_models_result',
  component: QuantifySamplesViewer,
});
