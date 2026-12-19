import { useEffect, useState } from 'react';
import type { ResultRecord, streamfindApiClient } from '../framework/backend/streamfindApiClient';
import type { JsonValue } from '../framework/backend/protocol';
import type { FrontendPluginApi } from '../framework/plugins/pluginTypes';
import { ArtifactViewerHost } from '../framework/viewers/ArtifactViewerHost';
import { displayArtifactPayload } from './results/artifactDisplay';
import { latestPublishedResult } from '../framework/artifacts/liveResult';

type Props = {
  id: string;
  nodeNumber?: string;
  title: string;
  artifact: ResultRecord;
  sessionId: string;
  viewerId: string | null;
  viewerName?: string;
  mode: 'table' | 'default';
  pluginApi?: FrontendPluginApi;
  resultLabels?: Record<string, string>;
  currentResults?: ResultRecord[];
  client?: streamfindApiClient;
  onClose: () => void;
};

export function ResultWorkspaceWindow({ id, nodeNumber, title, artifact, sessionId, viewerId, viewerName, mode, pluginApi, resultLabels, currentResults, client, onClose }: Props) {
  const [loaded, setLoaded] = useState<{ id: string; artifact?: ResultRecord; payload?: JsonValue | null; error?: string } | null>(null);
  const payload = artifact.payload !== undefined ? artifact.payload : loaded?.id === artifact.result_id ? loaded.payload : undefined;
  const error = loaded?.id === artifact.result_id ? loaded.error : undefined;
  useEffect(() => {
    if (artifact.representation !== 'json' || artifact.payload !== undefined) return;
    const resultId = artifact.result_id;
    if (!client) { setLoaded({ id: resultId, error: 'The result payload cannot be loaded because no service client is available.' }); return; }
    let active = true;
    void client.resultPayload(sessionId, resultId).then((value) => {
      if (active) setLoaded({ id: resultId, artifact, payload: value });
    }).catch((issue: unknown) => {
      if (active) setLoaded({ id: resultId, error: issue instanceof Error ? issue.message : 'The result payload could not be loaded.' });
    });
    return () => { active = false; };
  }, [artifact.result_id, artifact.representation, artifact.payload, client, sessionId]);
  const pending = artifact.representation === 'json' && artifact.payload === undefined && loaded?.id !== artifact.result_id;
  const displayedArtifact = pending && loaded?.artifact && viewerId ? { ...loaded.artifact, payload: loaded.payload } :
    artifact.representation === 'json' && payload !== undefined ? { ...artifact, payload } : artifact;
  return <ArtifactViewerHost
    windowId={id} nodeNumber={nodeNumber} title={title} viewerName={viewerName}
    artifact={displayedArtifact}
    sessionId={sessionId} viewerId={viewerId ?? undefined} mode={mode} pluginApi={pluginApi} resultLabels={resultLabels} currentResults={currentResults}
    awaitingResult={currentResults !== undefined && !latestPublishedResult(artifact, currentResults)}
    loadingResult={Boolean(pending && viewerId && !error)}
    variant={viewerId ? 'visualization' : artifact.representation === 'table' || mode === 'table' ? 'wide' : 'json'}
    onClose={onClose}
    fallback={artifact.representation === 'json' && payload === undefined
      ? <div className="sf-artifact-viewer-json" role={error ? 'alert' : 'status'}>{error ?? 'Loading result…'}</div>
      : <pre className="sf-artifact-viewer-json">{displayArtifactPayload(artifact, payload ?? artifact.payload)}</pre>}
  />;
}
