import { describe, expect, it } from 'vitest';
import type { ResultRecord } from '../../framework/backend/streamfindApiClient';
import { artifactContractMatches, artifactSummary, displayArtifactPayload, displayResultId, prettyArtifactPayload } from './artifactDisplay';

const artifact: ResultRecord = {
  result_id: 'artifact-1',
  contract_id: 'sf:table',
  representation: 'table',
  columns: [{ name: 'mz', type: 'double' }],
  row_count: 2,
  producer_operation: 'operation',
  producer_instance: 'instance',
  workflow_revision: 1,
  status: 'completed',
};

describe('artifact display model', () => {
  it('displays typed matrices with their declared dimensions', () => {
    const matrix = { ...artifact, representation: 'json', artifact: {
      shape: 'array', element_type: 'float64', dimensions: [2, 3], layout: 'row_major',
    } };
    expect(artifactSummary(matrix)).toBe('Array · 2 × 3');
    expect(JSON.parse(displayArtifactPayload(matrix, [1, 2, 3, 4, 5, 6]))).toEqual([[1, 2, 3], [4, 5, 6]]);
    expect(JSON.parse(displayArtifactPayload(matrix, [1, 2]))).toEqual([1, 2]);
  });
  it('summarizes table artifacts without loading payload data', () => {
    expect(artifactSummary(artifact)).toBe('1 columns · 2 rows');
    expect(artifactSummary(artifact)).not.toContain('Arrow');
    expect(artifactSummary({ ...artifact, columns: [{ name: 'mz', type: 'double' }, { name: 'rt', type: 'double' }] }))
      .not.toContain('mz');
    expect(artifactSummary({ ...artifact, row_count: 134118 })).toContain('134,118 rows');
  });

  it('pretty-prints typed JSON values without parsing JSON-looking strings', () => {
    expect(prettyArtifactPayload({ value: 1 })).toContain('"value": 1');
    expect(JSON.parse(prettyArtifactPayload('{"value":1}'))).toBe('{"value":1}');
    expect(JSON.parse(prettyArtifactPayload('raw text'))).toBe('raw text');
  });

  it('matches qualified artifact contracts', () => {
    expect(artifactContractMatches('sf:table', 'table')).toBe(true);
  });

  it('shortens the displayed result ID without changing the stored identifier', () => {
    expect(displayResultId('result.mass_spec.chromatograms.load_chromatograms.2.chromatograms_result.abc-0'))
      .toBe('mass_spec.chromatograms.load_chromatograms.2.chromatograms_result.abc-0');
  });

  it('summarizes JSON artifacts without exposing their raw payload', () => {
    const payload = JSON.stringify({
      samples_group_a: 3,
      samples_group_b: 4,
      variables_tested: 11192,
      significant_variables: 27,
    });
    const summary: ResultRecord = {
      ...artifact,
      contract_id: 'sfstat:fold_change_diagnostics_result',
      representation: 'json',
      payload,
    };
    expect(artifactSummary(summary)).toBe(`JSON\nString · ${payload.length} characters`);
  });

  it('summarizes metadata-only JSON descriptors without requiring payload hydration', () => {
    expect(artifactSummary({ ...artifact, representation: 'json', payload: undefined })).toBe('JSON result · open to view');
  });

  it('summarizes debug JSON generically without rendering log content', () => {
    const payload = JSON.stringify({ analysis: 'sample', enabled: true, log_path: 'debug.txt', log_text: 'long log' });
    const debug: ResultRecord = {
      ...artifact,
      contract_id: 'sfmass:find_features_debug_result',
      representation: 'json',
      payload,
    };
    expect(artifactSummary(debug)).toBe(`JSON\nString · ${payload.length} characters`);
    expect(artifactSummary(debug)).not.toContain('long log');
  });
});
