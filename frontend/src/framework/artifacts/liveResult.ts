import type { ResultRecord } from '../backend/streamfindApiClient';

// Published result IDs are immutable. A viewer follows the producer's output port.
export function resultSourceKey(result: ResultRecord): string {
  return JSON.stringify([result.producer_instance, result.output_port || result.output_port_id || result.contract_id]);
}

export function latestPublishedResult(source: ResultRecord, inventory: ResultRecord[]): ResultRecord | undefined {
  const key = resultSourceKey(source);
  return inventory.find((result) => result.status === 'published' && resultSourceKey(result) === key);
}
