import type { ReactNode } from 'react';
import { WorkspaceWindow } from '../windows/WorkspaceWindows';

type ViewerShellProps = {
  title: string;
  subtitle?: string;
  variant?: 'json' | 'wide' | 'visualization';
  onClose: () => void;
  windowId?: string;
  nodeNumber?: string;
  viewerName?: string;
  showHeader?: boolean;
  children: ReactNode;
};

export function ViewerShell({
  title, subtitle, variant = 'json', onClose, windowId, nodeNumber, viewerName, showHeader = true, children,
}: ViewerShellProps) {
  return (
    <WorkspaceWindow id={windowId} title={title} subtitle={subtitle} nodeNumber={nodeNumber}
      kind={viewerName || `${variant === 'visualization' ? 'Visualization' : variant === 'wide' ? 'Table' : 'JSON'} viewer`}
      backdropClassName="sf-artifact-viewer-backdrop"
      className={`sf-artifact-viewer ${variant}${showHeader ? '' : ' sf-artifact-viewer-content-only'}`}
      closeLabel="Close result viewer" onClose={onClose} showHeader={showHeader}>
      {children}
    </WorkspaceWindow>
  );
}
