import { QuantifySamplesViewer } from '../../QuantifySamplesViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.mrm_calibration_observations_result.mrm_calibration',
  viewerId: 'mass-spec.calibration-result.calibration-viewer',
  name: 'MRM calibration observations viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#mrm_calibration_observations_result',
  component: QuantifySamplesViewer,
});
