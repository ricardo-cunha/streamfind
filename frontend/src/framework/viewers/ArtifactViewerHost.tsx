import type { ReactNode } from 'react';
import type { ResultRecord } from '../backend/streamfindApiClient';
import type { FrontendPluginApi } from '../plugins/pluginTypes';
import { ViewerResolver } from './ViewerResolver';
import { ViewerShell } from './ViewerShell';
import { ViewerErrorBoundary } from './ViewerErrorBoundary';

export type ArtifactViewerHostProps = {
  artifact: ResultRecord;
  sessionId: string;
  viewerId?: string;
  mode?: 'table' | 'default';
  pluginApi?: FrontendPluginApi;
  resultLabels?: Record<string, string>;
  currentResults?: ResultRecord[];
  awaitingResult?: boolean;
  loadingResult?: boolean;
  title?: string;
  windowId?: string;
  nodeNumber?: string;
  viewerName?: string;
  variant?: 'json' | 'wide' | 'visualization';
  showHeader?: boolean;
  onClose: () => void;
  fallback: ReactNode;
};

export function ArtifactViewerHost({
  artifact,
  sessionId,
  viewerId,
  mode = 'default',
  pluginApi,
  resultLabels,
  currentResults,
  awaitingResult = false,
  loadingResult = false,
  title = artifact.contract_id,
  windowId,
  nodeNumber,
  viewerName,
  variant = viewerId || artifact.representation === 'table' || mode === 'table' ? 'wide' : 'json',
  showHeader = true,
  onClose,
  fallback,
}: ArtifactViewerHostProps) {
  const context = {
    sessionId,
    resultId: artifact.result_id,
    semanticType: artifact.contract_id,
    artifact,
    pluginApi,
    resultLabels,
    currentResults,
  };

  return (
    <ViewerShell
      windowId={windowId}
      nodeNumber={nodeNumber}
      viewerName={viewerName}
      title={title}
      subtitle={`${artifact.representation} · result ${artifact.result_id}`}
      variant={variant}
      showHeader={showHeader}
      onClose={onClose}
    >
      {(awaitingResult || loadingResult) && <div role="status">{loadingResult ? 'Loading result…' : 'Result cleared. Waiting for the node to publish a new result.'}</div>}
      <ViewerErrorBoundary resultId={artifact.result_id} hidden={awaitingResult || loadingResult}>
        {artifact.representation === 'json' && artifact.payload === undefined && !viewerId ? (
          fallback
        ) : viewerId || mode === 'table' || artifact.representation === 'table' ? (
          <ViewerResolver viewerId={viewerId} context={context} fallback={fallback} />
        ) : (
          fallback
        )}
      </ViewerErrorBoundary>
    </ViewerShell>
  );
}
