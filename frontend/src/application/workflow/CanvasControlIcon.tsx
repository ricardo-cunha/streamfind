import { workflowFunctionPath } from './workflowFunctionIcon';

const paths = {
  home: 'M3 9.5 10 3l7 6.5V17h-5v-5H8v5H3z',
  zoomIn: 'M10 4v12M4 10h12',
  zoomOut: 'M4 10h12',
  arrange: 'M2.5 3.5h5v4h-5zM12.5 3.5h5v4h-5zM7.5 13h5v4h-5zM5 7.5V10h10V7.5m-5 2.5v3',
  collapse: 'M5.5 3.5 10 8l4.5-4.5m-10 6.5h11m-10 6.5L10 12l4.5 4.5',
  grid: 'M4 4h.01M10 4h.01M16 4h.01M4 10h.01M10 10h.01M16 10h.01M4 16h.01M10 16h.01M16 16h.01',
  legend: 'M3 3.5h3v3H3zM3 13.5h3v3H3zM10 5h7m-7 10h7',
  add: 'M4 3h12a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1Zm6 4v6m-3-3h6',
  group: 'M3 7V3h4m6 0h4v4m0 6v4h-4m-6 0H3v-4m3-4h3v3H6zm6 0h3v3h-3z',
  createFunction: 'M16.5 7v6M13.5 10h6',
  importFunction: 'M16.5 6.5v7m-2.5-2.5 2.5 2.5 2.5-2.5',
  exportFunction: 'M16.5 13.5v-7m-2.5 2.5 2.5-2.5 2.5 2.5',
  versionFunction: 'M5 6.5v7m0-3.5h4.5A5.5 5.5 0 0 0 15 4.5M7 4.5a2 2 0 1 1-4 0 2 2 0 0 1 4 0Zm0 11a2 2 0 1 1-4 0 2 2 0 0 1 4 0Zm10-13a2 2 0 1 1-4 0 2 2 0 0 1 4 0Z',
  editFunctionInterface: 'M2.5 5h4m4 0h7M2.5 10h8m4 0h3m-15 5h3m4 0h8M10.5 3v4m4 1v4m-5 1v4',
  parentWorkflow: 'M6 17H4V3h12v5m-3 5 3-3 3 3m-3-3v5a2 2 0 0 1-2 2H9',
  save: 'M4 3h10l3 3v10a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1Zm3 0v5h6V3M6.5 17v-6h7v6',
  metadata: 'M3 3.5h7l7 7-6.5 6.5-7.5-7.5zM6.5 7h.01',
  discard: 'M3 4v4h4m-4 0a7.5 7.5 0 1 1 0 5m7-7v4l2.5 2.5',
  reset: 'M3.3 11 11 3.3a1 1 0 0 1 1.4 0l4.3 4.3a1 1 0 0 1 0 1.4L9 16.7H7L3.3 13a1.4 1.4 0 0 1 0-2Zm3.2-3.2 6 6M9 16.7h8.5',
  undo: 'M7 4.5 3 8.5l4 4M3 8.5h9a5 5 0 0 1 5 5V16',
  redo: 'M13 4.5l4 4-4 4m4-4H8a5 5 0 0 0-5 5V16',
  clearCache: 'M14 5c0-1.4-2.5-2.5-5.5-2.5S3 3.6 3 5s2.5 2.5 5.5 2.5S14 6.4 14 5Zm0 0v4M3 5v10c0 1.4 2.5 2.5 5.5 2.5H10M3 10c0 1.4 2.5 2.5 5.5 2.5H10m2.5.5 4 4m0-4-4 4',
  clearResults: 'M3 5.5h14m-9.5 0V3h5v2.5m3 0-.8 10.6a1 1 0 0 1-1 .9H6.3a1 1 0 0 1-1-.9L4.5 5.5m4 3.5v5m3-5v5',
  exportWorkflow: 'M5 9V3h6l4 4v2m-5-6v5h5M3 13v4h14v-4m-7-3v5m-2.5-2.5L10 15l2.5-2.5',
  loadWorkflow: 'M15.5 7V5H9L7 3.5H3.5v12a1 1 0 0 0 1 1h10.7a1 1 0 0 0 1-.7l1.8-7H6.7l-3.2 6.7',
  validate: 'M10 2.5 16 5v4.5c0 3.4-2 5.9-6 8-4-2.1-6-4.6-6-8V5zM7 9.5l2 2 4-4',
  run: 'M6 4.5a.7.7 0 0 1 1.05-.6l9 5.5a.7.7 0 0 1 0 1.2l-9 5.5a.7.7 0 0 1-1.05-.6z',
  stop: 'M6 4h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2z',
} as const;

export type CanvasControlIconName = keyof typeof paths;

export function CanvasControlIcon({ name }: { name: CanvasControlIconName }) {
  const filled = name === 'run' || name === 'stop';
  const functionAction = name === 'createFunction' || name === 'importFunction' || name === 'exportFunction';

  return (
    <svg
      viewBox="0 0 20 20"
      fill={filled ? 'currentColor' : 'none'}
      stroke={filled ? 'none' : 'currentColor'}
      strokeWidth={name === 'grid' ? 2 : 1.5}
      strokeLinecap="round"
      strokeLinejoin="round"
      aria-hidden="true"
      focusable="false"
    >
      {functionAction ? (
        <path d={workflowFunctionPath} transform="translate(-0.75 2.8) scale(0.6)" strokeWidth="2.25" />
      ) : null}
      <path d={paths[name]} />
    </svg>
  );
}
