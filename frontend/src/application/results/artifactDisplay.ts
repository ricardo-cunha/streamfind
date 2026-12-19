import type { ResultRecord } from '../../framework/backend/streamfindApiClient';
import type { JsonValue } from '../../framework/backend/protocol';

export function artifactSummary(artifact: ResultRecord): string {
  if (artifact.representation === 'table') {
    const columns = Array.isArray(artifact.columns) ? artifact.columns : [];
    return `${columns.length} columns · ${(artifact.row_count ?? 0).toLocaleString('en-US')} rows`;
  }
  const dimensions = artifact.artifact?.dimensions;
  if (artifact.artifact?.shape === 'array' && dimensions && dimensions.length > 1) {
    return `Array · ${dimensions.map((n) => n.toLocaleString('en-US')).join(' × ')}`;
  }
  if (artifact.payload === undefined) return 'JSON result · open to view';
  return `JSON\n${summarizeJsonPayload(artifact.payload)}`;
}

export function displayResultId(resultId: string): string {
  return resultId.replace(/^result[.-]/, '');
}

function parseJsonPayload(payload: ResultRecord['payload']): JsonValue | null {
  const value: unknown = payload;
  if (
    value === null ||
    typeof value === 'string' ||
    typeof value === 'number' ||
    typeof value === 'boolean' ||
    Array.isArray(value) ||
    (typeof value === 'object' && value !== null)
  ) {
    return value as JsonValue;
  }
  return null;
}

function summarizeJsonPayload(payload: ResultRecord['payload']): string {
  const value = parseJsonPayload(payload);
  if (value === null) return 'Text value';
  if (Array.isArray(value)) return `Array · ${value.length.toLocaleString('en-US')} items`;
  if (typeof value === 'object') return `Object · ${Object.keys(value).length.toLocaleString('en-US')} fields`;
  if (typeof value === 'string') return `String · ${value.length.toLocaleString('en-US')} characters`;
  return `${typeof value} value`;
}

export function prettyArtifactPayload(payload: ResultRecord['payload']): string {
  return JSON.stringify(payload ?? null, null, 2);
}

export function displayArtifactPayload(artifact: ResultRecord, payload: ResultRecord['payload']): string {
  const dimensions = artifact.artifact?.dimensions;
  if (artifact.artifact?.shape !== 'array' || artifact.artifact.layout !== 'row_major' ||
      !dimensions || dimensions.length < 2 || !Array.isArray(payload) ||
      dimensions.some((n) => !Number.isSafeInteger(n) || n < 0) ||
      dimensions.reduce((a, b) => a * b, 1) !== payload.length) return prettyArtifactPayload(payload);
  let index = 0;
  const reshape = (depth: number): JsonValue => depth === dimensions.length
    ? payload[index++] : Array.from({ length: dimensions[depth] }, () => reshape(depth + 1));
  return prettyArtifactPayload(reshape(0));
}

export function artifactContractMatches(artifactContract: string, portContract?: string): boolean {
  if (!portContract) return false;
  if (artifactContract === portContract) return true;
  const local = (value: string) => value.split('#').at(-1)?.split(':').at(-1) ?? value;
  return local(artifactContract) === local(portContract);
}

export function isJsonArtifact(artifact: ResultRecord): boolean {
  return artifact.representation === 'json';
}
