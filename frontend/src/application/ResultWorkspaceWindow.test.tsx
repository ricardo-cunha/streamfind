import { act, cleanup, render, screen } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { ResultRecord, streamfindApiClient } from '../framework/backend/streamfindApiClient';
import { ResultWorkspaceWindow } from './ResultWorkspaceWindow';

vi.mock('../framework/viewers/ArtifactViewerHost', () => ({
  ArtifactViewerHost: ({ artifact }: { artifact: ResultRecord }) => <div data-testid="artifact">{JSON.stringify(artifact)}</div>,
}));

afterEach(cleanup);

describe('result workspace window', () => {
  it('loads the replacement payload and ignores a late response from the previous result', async () => {
    let finishOld!: (value: string) => void;
    const client = { resultPayload: vi.fn((_: string, id: string) => id === 'old'
      ? new Promise<string>((resolve) => { finishOld = resolve; }) : Promise.resolve('new payload')) } as unknown as streamfindApiClient;
    const artifact: ResultRecord = { result_id: 'old', contract_id: 'array', representation: 'json',
      producer_instance: '1', producer_operation: 'op', workflow_revision: 1, status: 'published' };
    const props = { id: 'window', title: 'Array', artifact, sessionId: 'session', viewerId: null,
      mode: 'default' as const, client, onClose: vi.fn() };
    const { rerender } = render(<ResultWorkspaceWindow {...props} />);
    await act(async () => { rerender(<ResultWorkspaceWindow {...props} artifact={{ ...artifact, result_id: 'new' }} />); });
    expect(screen.getByTestId('artifact')).toHaveTextContent('new payload');
    await act(async () => { finishOld('old payload'); });
    expect(screen.getByTestId('artifact')).not.toHaveTextContent('old payload');
  });
});
