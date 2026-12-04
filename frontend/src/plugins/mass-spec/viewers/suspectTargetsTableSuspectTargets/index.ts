import { SuspectTargetsViewer } from '../../SuspectTargetsViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.suspect_targets_result.suspect_targets_viewer',
  viewerId: 'mass-spec.suspect-targets-result.suspect-targets-viewer',
  name: 'Suspect targets',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#suspect_targets_result',
  component: SuspectTargetsViewer,
});
