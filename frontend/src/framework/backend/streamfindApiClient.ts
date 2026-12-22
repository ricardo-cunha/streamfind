import type {
  ServiceCapabilities,
  ServiceSession,
  streamfindEvent,
  ProjectSession,
  WorkflowStateResponse,
  RuntimeWorker,
  WorkflowDefinition,
  WorkflowDefinitionResponse,
  WorkflowEventHistoryResponse,
  JsonValue,
  CapabilityIndexResponse,
  CapabilityModulesResponse,
  CapabilityOperationSummary,
  CapabilityOperationsRequest,
  BackendCapability,
  DependencyDescriptor,
  DependencyInstallResult,
  WorkflowDemoMetadata,
  SchedulerSettingsSnapshot,
} from './protocol';

export type { ProjectSession, ServiceCapabilities } from './protocol';

export type ServiceState = 'disconnected' | 'connecting' | 'initializing' | 'ready' | 'reconnecting' | 'failed';
export type ServiceControlAction = 'start' | 'stop' | 'restart';
export type SessionResponse = ServiceSession;
export type CapabilitiesResponse = ServiceCapabilities;
export type FileSystemEntry = {
  name: string;
  path: string;
  isDirectory: boolean;
  size?: number;
};
export type ResultRecord = {
  result_id: string;
  contract_id: string;
  representation: 'json' | 'table' | string;
  payload?: JsonValue | null;
  artifact?: { shape?: string; element_type?: string; dimensions?: number[]; layout?: string };
  output_port?: string;
  output_port_id?: string;
  node_number?: string;
  scope_path?: string;
  row_count?: number;
  columns?: Array<{ name: string; type: string }>;
  producer_operation: string;
  producer_instance: string;
  run_id?: string;
  workflow_revision: number;
  provenance?: { lineage_inputs?: Array<{ result_id: string; source_port: string; target_port: string }> };
  status: string;
  created_at?: string;
};
export type ResultDataRequest = {
  result_id: string;
  offset?: number;
  limit?: number;
  search?: string;
  sort_column?: string;
  descending?: boolean;
};
export type ResultDataResponse = {
  result_id: string;
  columns: Array<{ name: string; type: string }>;
  rows: Array<Record<string, string | null>>;
  offset: number;
  limit: number;
  total_rows: number;
};

function normalizeCell(value: unknown): string | null {
  if (value === null || value === undefined) return null;
  if (typeof value === 'string') return value;
  if (typeof value === 'number' || typeof value === 'boolean') return String(value);
  try {
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

function normalizeResultData(value: unknown, preserveComplexCells = false): ResultDataResponse {
  const candidate = (value && typeof value === 'object' ? value : {}) as Partial<ResultDataResponse> & {
    data?: Partial<ResultDataResponse>;
    rows?: unknown;
  };
  const nested = candidate.data && typeof candidate.data === 'object' ? candidate.data : candidate;
  const rawRows = Array.isArray(nested.rows) ? nested.rows : [];
  const rows = rawRows.map((row) => {
    if (Array.isArray(row)) {
      const columns = Array.isArray(nested.columns) ? nested.columns : [];
      return Object.fromEntries(
        columns.map((column, index) => [column.name, preserveComplexCells ? row[index] : normalizeCell(row[index])]),
      ) as Record<string, unknown>;
    }
    if (!row || typeof row !== 'object') return {};
    if (preserveComplexCells) {
      // Plot viewers can consume decoded arrays directly; stringify+parse of
      // large EIC columns otherwise copies the same point arrays twice.
      return row as Record<string, unknown>;
    }
    return Object.fromEntries(Object.entries(row).map(([key, cell]) => [key, normalizeCell(cell)])) as Record<string, unknown>;
  });
  const columns = Array.isArray(nested.columns)
    ? nested.columns
        .filter((column): column is { name: string; type: string } =>
          Boolean(column && typeof column === 'object' && typeof column.name === 'string'),
        )
        .map((column) => ({ name: column.name, type: typeof column.type === 'string' ? column.type : 'VARCHAR' }))
    : [];
  return {
    result_id: typeof nested.result_id === 'string' ? nested.result_id : '',
    columns,
    rows: rows as Array<Record<string, string | null>>,
    offset: typeof nested.offset === 'number' ? nested.offset : 0,
    limit: typeof nested.limit === 'number' ? nested.limit : rows.length,
    total_rows: typeof nested.total_rows === 'number' ? nested.total_rows : rows.length,
  };
}
export type ResultQueryFilter = {
  column: string;
  operator: 'eq' | 'neq' | 'gt' | 'gte' | 'lt' | 'lte' | 'between' | 'in' | 'is_null' | 'is_not_null';
  value?: JsonValue;
  values?: JsonValue[];
  min?: JsonValue;
  max?: JsonValue;
};
export type ResultQueryRequest = {
  result_id: string;
  mode?: 'page' | 'sample' | 'detail' | 'eic' | 'visualization' | 'distinct';
  distinct_columns?: string[];
  columns?: string[];
  filters?: ResultQueryFilter[];
  offset?: number;
  limit?: number;
  search?: string;
  sort_column?: string;
  descending?: boolean;
  x_column?: string;
  y_column?: string;
  x_min?: number;
  x_max?: number;
  row_keys?: string[];
  sampling_strategy?: 'ordered' | 'grid';
  x_bins?: number;
  y_bins?: number;
  eic_max_points?: number;
  trace_columns?: string[];
  max_points_per_trace?: number;
  /** Keep decoded JSON arrays/objects intact for viewers that plot them. */
  preserveComplexCells?: boolean;
  /** Encode result rows as positional arrays to reduce large JSON responses. */
  compact_rows?: boolean;
};
export type ResultQueryResponse<TCell = string | null> = Omit<ResultDataResponse, 'rows'> & {
  rows: Array<Record<string, TCell>>;
  returned_rows: number;
  mode: 'page' | 'sample' | 'detail' | 'eic' | 'visualization' | 'distinct';
  has_more: boolean;
  distinct?: Record<string, JsonValue[]>;
};
export type ResultTraceRequest = {
  result_id: string;
  trace_type: 'eic' | 'ms1' | 'ms2';
  filters?: ResultQueryFilter[];
  row_keys?: string[];
  limit?: number;
};
export type ResultTraceResponse = {
  result_id: string;
  trace_type: 'eic' | 'ms1' | 'ms2';
  traces: Array<Record<string, unknown>>;
  returned_rows: number;
};

// Result payloads are immutable once published. Sharing in-flight and recent
// queries prevents tab switches and repeated viewer mounts from transferring
// and normalizing the same rows again. The bounded cache is keyed by project
// session and the complete query, so filters and viewports remain isolated.
const resultQueryCache = new Map<string, Promise<ResultQueryResponse<unknown>>>();
const RESULT_QUERY_CACHE_LIMIT = 128;

function resultQueryCacheKey(endpoint: string, sessionId: string, request: ResultQueryRequest): string {
  return `${endpoint}\n${sessionId}\n${JSON.stringify(request)}`;
}

function invalidateResultQueryCache(endpoint: string, sessionId: string): void {
  const prefix = `${endpoint}\n${sessionId}\n`;
  for (const key of resultQueryCache.keys()) {
    if (key.startsWith(prefix)) resultQueryCache.delete(key);
  }
}

function rememberResultQuery(key: string, request: Promise<ResultQueryResponse<unknown>>): Promise<ResultQueryResponse<unknown>> {
  resultQueryCache.set(key, request);
  while (resultQueryCache.size > RESULT_QUERY_CACHE_LIMIT) {
    const oldest = resultQueryCache.keys().next().value;
    if (typeof oldest !== 'string') break;
    resultQueryCache.delete(oldest);
  }
  return request;
}

function normalizeResultRecord(value: ResultRecord): ResultRecord {
  const candidate = value as ResultRecord & { columns?: unknown };
  if (typeof candidate.result_id !== 'string' || !candidate.result_id.trim())
    throw new Error('Result inventory record is missing its published result_id.');
  return {
    ...candidate,
    columns: Array.isArray(candidate.columns) ? candidate.columns : [],
  };
}
export type StructureSvgRequest = {
  smiles?: string | null;
  inchi?: string | null;
  width?: number;
  height?: number;
  bond_color?: string;
};
export type IsotopePatternRequest = {
  formula: string;
  charge?: number;
  probability?: number;
  max_peaks?: number;
};
export type IsotopePatternResponse = {
  formula: string;
  mz: number[];
  probability: number[];
  labels: string[];
};

type EventHandler = (event: streamfindEvent) => void;

const defaultBaseUrl = window.location.origin;

export class streamfindApiClient {
  private socket: WebSocket | null = null;
  private reconnectTimer: number | null = null;
  private reconnectAttempt = 0;
  private closed = false;
  private connectionGeneration = 0;
  private readonly eventHandlers = new Set<EventHandler>();

  constructor(private readonly baseUrl = defaultBaseUrl) {}

  endpoint(): string {
    return this.baseUrl;
  }

  async connect(onState: (state: ServiceState) => void): Promise<SessionResponse> {
    this.closed = false;
    const generation = ++this.connectionGeneration;
    onState('connecting');
    try {
      onState('initializing');
      const response = await fetch(`${this.baseUrl}/session`);
      if (generation !== this.connectionGeneration) throw new Error('stale service connection attempt');
      if (!response.ok) throw new Error(`Session request failed (${response.status})`);
      const session = (await response.json()) as SessionResponse;
      await this.capabilitiesIndex();
      await this.openEvents(onState, generation);
      this.reconnectAttempt = 0;
      onState('ready');
      return session;
    } catch (error) {
      if (generation !== this.connectionGeneration) throw error;
      onState('failed');
      this.scheduleReconnect(onState);
      throw error;
    }
  }

  async capabilities(): Promise<CapabilitiesResponse> {
    const response = await fetch(`${this.baseUrl}/capabilities`);
    if (!response.ok) throw new Error(`Capabilities request failed (${response.status})`);
    return response.json() as Promise<CapabilitiesResponse>;
  }

  async dependencies(): Promise<DependencyDescriptor[]> {
    const response = await fetch(`${this.baseUrl}/dependencies`);
    if (!response.ok) throw new Error(`Dependency discovery request failed (${response.status})`);
    const result = (await response.json()) as { dependencies?: DependencyDescriptor[] };
    return result.dependencies || [];
  }

  async install_dependencies(dependencyIds: string[], allowNetwork = false): Promise<DependencyInstallResult[]> {
    const response = await fetch(`${this.baseUrl}/dependencies/install`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ dependency_ids: dependencyIds, allow_network: allowNetwork }),
    });
    const result = (await response.json()) as { results?: DependencyInstallResult[]; error?: string };
    if (!response.ok) throw new Error(result.error || `Dependency installation request failed (${response.status})`);
    return result.results || [];
  }

  async capabilitiesIndex(): Promise<CapabilityIndexResponse> {
    const response = await fetch(`${this.baseUrl}/capabilities/index`);
    if (!response.ok) throw new Error(`Capabilities index request failed (${response.status})`);
    return response.json() as Promise<CapabilityIndexResponse>;
  }

  async capabilityModules(plugin: string): Promise<CapabilityModulesResponse> {
    const response = await fetch(`${this.baseUrl}/capabilities/plugins/${encodeURIComponent(plugin)}/modules`);
    if (!response.ok) throw new Error(`Capability module request failed (${response.status})`);
    return response.json() as Promise<CapabilityModulesResponse>;
  }

  async capabilityOperations(
    options: CapabilityOperationsRequest & { includeSchema: true },
  ): Promise<BackendCapability[]>;
  async capabilityOperations(
    options: CapabilityOperationsRequest & { includeSchema?: false },
  ): Promise<CapabilityOperationSummary[]>;
  async capabilityOperations(
    options: CapabilityOperationsRequest,
  ): Promise<CapabilityOperationSummary[] | BackendCapability[]> {
    const query = new URLSearchParams({ plugin: options.plugin });
    if (options.module) query.set('module', options.module);
    if (options.search) query.set('search', options.search);
    if (options.includeSchema) query.set('include_schema', 'true');
    const response = await fetch(`${this.baseUrl}/capabilities/operations?${query.toString()}`);
    if (!response.ok) throw new Error(`Capability operations request failed (${response.status})`);
    const result = (await response.json()) as { operations: CapabilityOperationSummary[] | BackendCapability[] };
    return result.operations;
  }

  async capabilityOperation(canonicalId: string): Promise<BackendCapability> {
    const response = await fetch(`${this.baseUrl}/capabilities/operations/${encodeURIComponent(canonicalId)}`);
    if (!response.ok) throw new Error(`Capability operation request failed (${response.status})`);
    return response.json() as Promise<BackendCapability>;
  }

  async projects(): Promise<ProjectSession[]> {
    const response = await fetch(`${this.baseUrl}/projects`);
    if (!response.ok) throw new Error(`Project list request failed (${response.status})`);
    const result = (await response.json()) as { projects: ProjectSession[] };
    return result.projects;
  }

  async closeProject(sessionId: string): Promise<ProjectSession> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}`, { method: 'DELETE' });
    if (!response.ok) throw new Error(`Project close request failed (${response.status})`);
    return response.json() as Promise<ProjectSession>;
  }

  async schedulerSettings(sessionId: string): Promise<SchedulerSettingsSnapshot> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/configuration`);
    const result = (await response.json()) as SchedulerSettingsSnapshot & { error?: string };
    if (!response.ok) throw new Error(result.error || `Scheduler settings request failed (${response.status})`);
    return result;
  }

  async set_scheduler_settings(
    sessionId: string,
    configuration: SchedulerSettingsSnapshot,
  ): Promise<SchedulerSettingsSnapshot> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/configuration`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({
        configuration_revision: configuration.configuration_revision,
        scheduler_settings: configuration.scheduler_settings,
      }),
    });
    const result = (await response.json()) as SchedulerSettingsSnapshot & { error?: string };
    if (!response.ok) throw new Error(result.error || `Scheduler settings save failed (${response.status})`);
    return result;
  }

  async copyProject(sessionId: string, destinationProjectPath: string): Promise<void> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/copy`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ destination_project_path: destinationProjectPath }),
    });
    if (!response.ok) {
      let detail = '';
      try {
        const payload = (await response.json()) as { error?: string };
        detail = payload.error ? `: ${payload.error}` : '';
      } catch {
        // Keep the HTTP status when the service returned a non-JSON response.
      }
      throw new Error(`Project copy request failed (${response.status})${detail}`);
    }
  }

  async run_operation(
    sessionId: string,
    operationId: string,
    parameters: Record<string, unknown>,
    operationInstance?: string,
    scope?: { path: string; iterations: { loop_path: string; index: number; key?: string }[] },
  ): Promise<JsonValue> {
    const response = await fetch(
      `${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/operations/${encodeURIComponent(operationId)}`,
      {
        method: 'POST',
        headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ parameters, operation_instance: operationInstance || operationId, scope }),
      },
    );
    if (!response.ok) {
      let detail = '';
      try {
        const payload = (await response.json()) as { error?: string };
        detail = payload.error ? `: ${payload.error}` : '';
      } catch {
        // Preserve the HTTP status when the service returned no JSON body.
      }
      throw new Error(`Operation request failed (${response.status})${detail}`);
    }
    const result = (await response.json()) as { result: JsonValue };
    return result.result;
  }

  async cancelOperation(
    sessionId: string,
    operationInstance: string,
  ): Promise<{ state: string; worker?: RuntimeWorker | null }> {
    const response = await fetch(
      `${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/operations/${encodeURIComponent(operationInstance)}/cancel`,
      { method: 'POST', headers: { 'content-type': 'application/json' }, body: '{}' },
    );
    if (!response.ok) throw new Error(`Operation cancellation request failed (${response.status})`);
    return response.json() as Promise<{ state: string }>;
  }

  async operationState(
    sessionId: string,
    operationInstance: string,
  ): Promise<{ state: string; worker?: RuntimeWorker | null }> {
    const response = await fetch(
      `${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/operations/${encodeURIComponent(operationInstance)}/state`,
    );
    if (!response.ok) throw new Error(`Operation state request failed (${response.status})`);
    return response.json() as Promise<{ state: string; worker?: RuntimeWorker | null }>;
  }

  async clearWorkflowHistory(sessionId: string): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow/history/clear`, {
      method: 'POST',
    });
    const result = (await response.json()) as WorkflowDefinitionResponse & { error?: string };
    if (!response.ok) throw new Error(result.error || `Workflow history clear request failed (${response.status})`);
    return result;
  }

  async clearResultCache(sessionId: string): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/cache/clear`, {
      method: 'POST',
    });
    const result = (await response.json()) as WorkflowDefinitionResponse & { error?: string };
    if (!response.ok) throw new Error(result.error || `Result cache clear request failed (${response.status})`);
    return result;
  }

  async clearAllResults(sessionId: string): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/clear`, {
      method: 'POST',
    });
    const result = (await response.json()) as WorkflowDefinitionResponse & { error?: string };
    if (!response.ok) throw new Error(result.error || `Result clear request failed (${response.status})`);
    invalidateResultQueryCache(this.baseUrl, sessionId);
    return result;
  }

  async workflowState(sessionId: string): Promise<WorkflowStateResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow/state`);
    if (!response.ok) throw new Error(`Workflow state request failed (${response.status})`);
    return response.json() as Promise<WorkflowStateResponse>;
  }

  async workflowEvents(sessionId: string, after = 0, limit = 500): Promise<WorkflowEventHistoryResponse> {
    const response = await fetch(
      `${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow/events?after=${after}&limit=${limit}`,
    );
    if (!response.ok) throw new Error(`Workflow event history request failed (${response.status})`);
    return response.json() as Promise<WorkflowEventHistoryResponse>;
  }

  async results(sessionId: string): Promise<ResultRecord[]> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results`);
    if (!response.ok) throw new Error(`Result inventory request failed (${response.status})`);
    const result = (await response.json()) as { results?: ResultRecord[] };
    return (result.results || []).map(normalizeResultRecord);
  }

  async currentResults(sessionId: string): Promise<ResultRecord[]> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/current`);
    if (!response.ok) throw new Error(`Current result inventory request failed (${response.status})`);
    const result = (await response.json()) as { results?: ResultRecord[] };
    return (result.results || []).map(normalizeResultRecord);
  }

  async clearNodeResults(sessionId: string, producerInstance: string): Promise<void> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/node/clear`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ producer_instance: producerInstance }),
    });
    if (!response.ok) {
      const body = (await response.json().catch(() => undefined)) as { error?: unknown } | undefined;
      const detail = typeof body?.error === 'string' && body.error.trim() ? `: ${body.error}` : '';
      throw new Error(`Node result cleanup failed (${response.status})${detail}`);
    }
    invalidateResultQueryCache(this.baseUrl, sessionId);
  }

  async resultData(sessionId: string, request: ResultDataRequest): Promise<ResultDataResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/data`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(request),
    });
    if (!response.ok) throw new Error(`Result data request failed (${response.status})`);
    return normalizeResultData(await response.json()) as ResultDataResponse;
  }

  async resultPayload(sessionId: string, resultId: string): Promise<JsonValue> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/data`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ result_id: resultId }),
    });
    if (!response.ok) throw new Error(`Result payload request failed (${response.status})`);
    const raw = (await response.json()) as { result_id?: unknown; payload?: unknown };
    if (raw.result_id !== resultId || !('payload' in raw))
      throw new Error('Result payload response did not match the requested result');
    return raw.payload as JsonValue;
  }

  resultQuery(
    sessionId: string,
    request: ResultQueryRequest & { preserveComplexCells: true },
  ): Promise<ResultQueryResponse<unknown>>;
  resultQuery(sessionId: string, request: ResultQueryRequest): Promise<ResultQueryResponse>;
  async resultQuery(sessionId: string, request: ResultQueryRequest): Promise<ResultQueryResponse<unknown>> {
    const key = resultQueryCacheKey(this.baseUrl, sessionId, request);
    const cached = resultQueryCache.get(key);
    if (cached) return cached;
    const pending = (async () => {
      const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/query`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(request),
      });
      if (!response.ok) {
        const body = (await response.json().catch(() => undefined)) as { error?: unknown } | undefined;
        const detail = typeof body?.error === 'string' && body.error.trim() ? `: ${body.error}` : '';
        throw new Error(`Result query request failed (${response.status})${detail}`);
      }
      const raw = (await response.json()) as Partial<ResultQueryResponse<unknown>>;
      const result = request.preserveComplexCells === true && Array.isArray(raw.rows) &&
        raw.rows.every((row) => row && typeof row === 'object' && !Array.isArray(row))
        ? (raw as ResultQueryResponse<unknown>)
        : normalizeResultData(raw, request.preserveComplexCells === true);
      return {
        ...result,
        returned_rows: typeof raw.returned_rows === 'number' ? raw.returned_rows : result.rows.length,
        mode: raw.mode ?? 'page',
        has_more: Boolean(raw.has_more),
        distinct: raw.distinct,
      } as ResultQueryResponse<unknown>;
    })();
    const remembered = rememberResultQuery(key, pending);
    void remembered.catch(() => {
      if (resultQueryCache.get(key) === remembered) resultQueryCache.delete(key);
    });
    return remembered;
  }

  async resultTrace(sessionId: string, request: ResultTraceRequest): Promise<ResultTraceResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/results/trace`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(request),
    });
    if (!response.ok) throw new Error(`Result trace request failed (${response.status})`);
    return (await response.json()) as ResultTraceResponse;
  }

  async structureSvg(request: StructureSvgRequest): Promise<string> {
    const response = await fetch(`${this.baseUrl}/chemistry/structure-svg`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(request),
    });
    const result = (await response.json()) as { svg?: string; error?: string };
    if (!response.ok || !result.svg)
      throw new Error(result.error || `Structure rendering request failed (${response.status})`);
    return result.svg;
  }

  async isotopePattern(request: IsotopePatternRequest): Promise<IsotopePatternResponse> {
    const response = await fetch(`${this.baseUrl}/chemistry/isotope-pattern`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(request),
    });
    const result = (await response.json()) as IsotopePatternResponse & { error?: string };
    if (
      !response.ok ||
      !Array.isArray(result.mz) ||
      !Array.isArray(result.probability) ||
      !Array.isArray(result.labels)
    )
      throw new Error(result.error || `Isotope pattern request failed (${response.status})`);
    return result;
  }

  async workflowDefinition(sessionId: string): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow`);
    if (!response.ok) throw new Error(`Workflow definition request failed (${response.status})`);
    return response.json() as Promise<WorkflowDefinitionResponse>;
  }

  async workflowDemos(): Promise<WorkflowDemoMetadata[]> {
    const response = await fetch(`${this.baseUrl}/workflow-demos`);
    if (!response.ok) throw new Error(`Workflow demo list request failed (${response.status})`);
    const result = (await response.json()) as { workflows?: WorkflowDemoMetadata[] };
    return result.workflows || [];
  }

  async validate_workflow(sessionId: string, workflow: WorkflowDefinition): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow/validate`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(workflow),
    });
    if (!response.ok) throw new Error(`Workflow validation request failed (${response.status})`);
    return response.json() as Promise<WorkflowDefinitionResponse>;
  }

  async saveWorkflow(sessionId: string, workflow: WorkflowDefinition): Promise<WorkflowDefinitionResponse> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(workflow),
    });
    const result = (await response.json()) as WorkflowDefinitionResponse & { error?: string };
    if (!response.ok) throw new Error(result.error || `Workflow save request failed (${response.status})`);
    return result;
  }

  async run_workflow(sessionId: string, executionMode: 'detailed' | 'pipeline' = 'detailed'): Promise<WorkflowStateResponse> {
    return this.workflowAction<WorkflowStateResponse>(sessionId, 'run', { execution_mode: executionMode });
  }

  async cancelWorkflow(sessionId: string): Promise<WorkflowStateResponse> {
    return this.workflowAction<WorkflowStateResponse>(sessionId, 'cancel');
  }

  private async workflowAction<T extends WorkflowStateResponse>(
    sessionId: string,
    action: string,
    request: Record<string, unknown> = {},
  ): Promise<T> {
    const response = await fetch(`${this.baseUrl}/projects/${encodeURIComponent(sessionId)}/workflow/${action}`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(request),
    });
    if (!response.ok) throw new Error(`Workflow ${action} request failed (${response.status})`);
    return response.json() as Promise<T>;
  }

  async controlService(action: ServiceControlAction): Promise<void> {
    const response = await fetch(`http://127.0.0.1:8788/control/${action}`, { method: 'POST' });
    if (!response.ok) throw new Error(`Service ${action} failed (${response.status})`);
  }

  async pickFiles(extensions: string[]): Promise<string[]> {
    const response = await fetch(`${this.baseUrl}/projects/file-picker/files`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ extensions }),
    });
    const result = (await response.json()) as { paths?: string[]; error?: string };
    if (!response.ok || !result.paths) throw new Error(result.error || `File selection failed (${response.status})`);
    return result.paths;
  }

  async pickSaveFile(): Promise<string> {
    const response = await fetch(`${this.baseUrl}/projects/file-picker/save-file`, { method: 'POST' });
    const result = (await response.json()) as { path?: string; error?: string };
    if (!response.ok || !result.path)
      throw new Error(result.error || `Output file selection failed (${response.status})`);
    return result.path;
  }

  async pickFolders(): Promise<string[]> {
    const response = await fetch(`${this.baseUrl}/projects/file-picker/folders`, { method: 'POST' });
    const result = (await response.json()) as { paths?: string[]; error?: string };
    if (!response.ok) {
      if (result.error?.toLocaleLowerCase().includes('cancel')) return [];
      throw new Error(result.error || `Folder selection failed (${response.status})`);
    }
    if (!result.paths) throw new Error(`Folder selection failed (${response.status})`);
    return result.paths;
  }

  async browseFileSystem(path = ''): Promise<{ path: string; entries: FileSystemEntry[]; shortcuts?: FileSystemEntry[] }> {
    const response = await fetch(`${this.baseUrl}/projects/file-picker/browse`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ path }),
    });
    const result = (await response.json()) as {
      path?: string;
      entries?: FileSystemEntry[];
      shortcuts?: FileSystemEntry[];
      error?: string;
    };
    if (!response.ok || typeof result.path !== 'string' || !result.entries)
      throw new Error(result.error || `Filesystem browse failed (${response.status})`);
    return { path: result.path, entries: result.entries, shortcuts: result.shortcuts ?? [] };
  }

  async pickPaths(extensions: string[]): Promise<string[]> {
    const response = await fetch(`${this.baseUrl}/projects/file-picker/paths`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ extensions }),
    });
    const result = (await response.json()) as { paths?: string[]; error?: string };
    if (!response.ok || !result.paths) throw new Error(result.error || `Path selection failed (${response.status})`);
    return result.paths;
  }

  async createProject(input: {
    session_id: string;
    project_path: string;
    metadata?: Record<string, unknown>;
    workflow_metadata?: Record<string, unknown>;
    mode?: 'create' | 'open';
  }): Promise<ProjectSession> {
    const response = await fetch(`${this.baseUrl}/projects`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(input),
    });
    const result = (await response.json()) as ProjectSession & { error?: string };
    if (!response.ok) throw new Error(result.error || `Project request failed (${response.status})`);
    return result;
  }

  subscribe(handler: EventHandler): () => void {
    this.eventHandlers.add(handler);
    return () => this.eventHandlers.delete(handler);
  }
  disconnect(): void {
    this.closed = true;
    this.connectionGeneration += 1;
    if (this.reconnectTimer !== null) window.clearTimeout(this.reconnectTimer);
    this.reconnectTimer = null;
    this.socket?.close();
    this.socket = null;
  }

  private scheduleReconnect(onState: (state: ServiceState) => void): void {
    if (this.closed || this.reconnectTimer !== null) return;
    const delay = Math.min(30_000, 1_000 * 2 ** this.reconnectAttempt++);
    this.reconnectTimer = window.setTimeout(() => {
      this.reconnectTimer = null;
      this.connect(onState).catch(() => undefined);
    }, delay);
  }

  private openEvents(onState: (state: ServiceState) => void, generation: number): Promise<void> {
    return new Promise((resolve, reject) => {
      const socket = new WebSocket(this.baseUrl.replace(/^http/, 'ws') + '/events');
      this.socket = socket;
      socket.onopen = () => {
        if (generation !== this.connectionGeneration) {
          socket.close();
          reject(new Error('stale event connection attempt'));
          return;
        }
        resolve();
      };
      socket.onerror = () => reject(new Error('Event channel connection failed'));
      socket.onclose = () => {
        if (this.socket === socket) this.socket = null;
        if (!this.closed && generation === this.connectionGeneration) {
          onState('reconnecting');
          this.scheduleReconnect(onState);
        }
      };
      socket.onmessage = (message) => {
        if (generation !== this.connectionGeneration) return;
        try {
          this.eventHandlers.forEach((handler) => handler(JSON.parse(message.data) as streamfindEvent));
        } catch {
          /* Ignore malformed event frames. */
        }
      };
    });
  }
}
