import { useEffect, useState } from 'react';
import type { ResultRecord, streamfindApiClient } from '../framework/backend/streamfindApiClient';
import type { JsonValue } from '../framework/backend/protocol';
import type { FrontendPluginApi } from '../framework/plugins/pluginTypes';
import { ArtifactViewerHost } from '../framework/viewers/ArtifactViewerHost';
import { prettyArtifactPayload } from './results/artifactDisplay';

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
  client?: streamfindApiClient;
  onClose: () => void;
};

export function ResultWorkspaceWindow({ id, nodeNumber, title, artifact, sessionId, viewerId, viewerName, mode, pluginApi, client, onClose }: Props) {
  const [payload, setPayload] = useState<JsonValue | null | undefined>(artifact.payload);
  const [error, setError] = useState<string | null>(null);
  useEffect(() => {
    if (artifact.representation !== 'json' || artifact.payload !== undefined) return;
    if (!client) { setError('The result payload cannot be loaded because no service client is available.'); return; }
    let active = true;
    void client.resultPayload(sessionId, artifact.result_id).then((value) => {
      if (active) setPayload(value);
    }).catch((issue: unknown) => {
      if (active) setError(issue instanceof Error ? issue.message : 'The result payload could not be loaded.');
    });
    return () => { active = false; };
  }, [artifact, client, sessionId]);
  return <ArtifactViewerHost
    windowId={id} nodeNumber={nodeNumber} title={title} viewerName={viewerName}
    artifact={artifact.representation === 'json' && payload !== undefined ? { ...artifact, payload } : artifact}
    sessionId={sessionId} viewerId={viewerId ?? undefined} mode={mode} pluginApi={pluginApi}
    variant={viewerId ? 'visualization' : artifact.representation === 'table' || mode === 'table' ? 'wide' : 'json'}
    onClose={onClose}
    fallback={artifact.representation === 'json' && payload === undefined
      ? <div className="sf-artifact-viewer-json" role={error ? 'alert' : 'status'}>{error ?? 'Loading result…'}</div>
      : <pre className="sf-artifact-viewer-json">{prettyArtifactPayload(payload ?? artifact.payload)}</pre>}
  />;
}
