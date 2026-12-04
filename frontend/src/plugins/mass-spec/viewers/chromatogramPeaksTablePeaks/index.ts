import { ChromatogramPeaksViewer } from '../../ChromatogramPeaksViewer';
import '../../massSpecViewerStyles';
import { createMassSpecViewerPlugin } from '../../massSpecViewerFactory';

export default createMassSpecViewerPlugin({
  id: 'native.viewer.mass_spec.chromatogram_peaks_result.chromatogram_peaks_viewer',
  viewerId: 'mass-spec.chromatogram-peaks-result.chromatogram-peaks-viewer',
  name: 'Chromatogram peak viewer',
  contract: 'https://streamfind.dev/catalogue/plugins/mass_spec#chromatogram_peaks_result',
  component: ChromatogramPeaksViewer,
});
