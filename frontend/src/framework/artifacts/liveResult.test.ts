import { describe, expect, it } from 'vitest';
import type { ResultRecord } from '../backend/streamfindApiClient';
import { latestPublishedResult, resultSourceKey } from './liveResult';

const result = (id: string, port = 'mean', node = '24'): ResultRecord => ({
  result_id: id, output_port: port, producer_instance: node, producer_operation: 'op',
  contract_id: 'real_array', representation: 'json', workflow_revision: 1, status: 'published',
});

describe('live result sources', () => {
  it('follows the same node and port across runs without mixing sibling outputs', () => {
    const old = result('old');
    const next = result('new');
    expect(resultSourceKey(old)).toBe(resultSourceKey(next));
    expect(latestPublishedResult(old, [result('other', 'sd'), result('elsewhere', 'mean', '25'), next])).toBe(next);
    expect(latestPublishedResult(old, [{ ...next, status: 'failed' }])).toBeUndefined();
  });
});
