import { streamfindApiClient, type ProjectSession } from '../framework/backend/streamfindApiClient';
import type { ServiceCapabilities } from '../framework/backend/protocol';
import CanvasShell from './CanvasShell';

export default function WorkflowCanvas({
  project,
  capabilities,
  client,
  onProjectHub,
  onOpenOntologyWiki,
}: {
  project: ProjectSession;
  capabilities: ServiceCapabilities;
  client: streamfindApiClient;
  onProjectHub: () => void;
  onOpenOntologyWiki?: (term?: string) => void;
}) {
  return (
    <CanvasShell
      project={project}
      capabilities={capabilities}
      surface="workflow"
      client={client}
      onProjectHub={onProjectHub}
      onOpenOntologyWiki={onOpenOntologyWiki}
    />
  );
}
