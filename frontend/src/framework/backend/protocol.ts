export type JsonValue = null | boolean | number | string | JsonValue[] | { [key: string]: JsonValue };

export type streamfindEvent = {
  type: string;
  project?: string | JsonValue;
  operation_id?: string;
  execution_id?: string;
  timestamp?: string;
  event_id?: number;
  timestamp_ms?: number;
  payload?: JsonValue;
};

export type WorkflowEventHistoryResponse = {
  project: string;
  events: streamfindEvent[];
  has_more: boolean;
  gap?: boolean;
  oldest_event_id?: number | null;
  latest_event_id?: number | null;
};

export type ServiceSession = {
  service: string;
  protocol_version: string;
  state: string;
  backend_version: string;
  service_instance?: {
    service_instance_id?: string;
    process_id?: number | null;
    endpoint?: string;
    state?: string;
    protocol_version?: string;
    executable?: string;
    manager_process_id?: number | null;
    manager_executable?: string;
    started_at?: string;
  };
  projects?: ProjectSession[];
};

export type ProjectSession = {
  session_id: string;
  project_path: string;
  database_size_bytes: number;
  plugins: string[];
  result_store?: {
    status?: string;
    published_count?: number;
    size_bytes?: number;
  };
  diagnostics?: Array<{
    severity: string;
    code: string;
    message: string;
  }>;
  initialization?: ProjectInitialization;
};

export type ProjectSchedulerSettings = {
  enabled: boolean;
  execution_mode: 'detailed' | 'pipeline';
  trigger: { type: 'interval'; seconds: number } | { type: 'after_completion'; delay_seconds: number };
  retry_policy?: { max_retries: number; retry_delay_seconds: number };
};

export type SchedulerSettingsSnapshot = {
  configuration_revision: number;
  scheduler_settings: ProjectSchedulerSettings;
};

export type ProjectInitialization = {
  required: boolean;
  state: 'not_required' | 'awaiting_input' | 'running' | 'completed' | 'failed';
  operation_id?: string;
  operation?: OperationCapability;
  operations?: OperationCapability[];
};

export type WorkflowState =
  'idle' | 'validated' | 'queued' | 'running' | 'cancelling' | 'completed' | 'failed' | 'cancelled' | 'interrupted';

export type WorkflowProgress = {
  completed: number;
  total: number;
  current_step: number;
  launch_id?: string;
};

export type RuntimeWorker = {
  id: string;
  kind: 'operation' | 'workflow' | string;
  operation_id: string;
  operation: string;
  process_id: number | null;
  process_group_id: number | null;
  job_id: string | null;
  state: 'starting' | 'running' | 'cancelling' | 'completed' | 'failed' | 'cancelled' | string;
  cancellation_mode: 'process' | string;
};

export type WorkflowStateResponse = {
  variable_outputs?: VariableOutputBinding[];
  session_id: string;
  state: WorkflowState;
  execution_id?: string;
  progress?: WorkflowProgress;
  worker?: RuntimeWorker | null;
};

export type VariableOutputBinding = {
  node_id: string;
  scope_path: string;
  output_result_ids: Record<string, string>;
};

export type WorkflowValidationResponse = WorkflowStateResponse & { valid: boolean };

export type WorkflowPosition = { x: number; y: number };

export type WorkflowOperationDefinition = {
  id: number;
  operation: string;
  parameters: Record<string, JsonValue>;
  inputs?: Record<string, JsonValue>;
  position?: WorkflowPosition;
  parameters_expanded?: boolean;
};

export type WorkflowConnectionDefinition = {
  source_operation: number;
  source_port: string;
  target_operation: number;
  target_port: string;
};

export type WorkflowSubgraphInputDefinition = {
  id: string;
  schema: JsonSchema;
  pref_label?: string;
  definition?: string;
  targets: Array<{ operation_id: number; target_port: string }>;
};

export type WorkflowSubgraphOutputDefinition = {
  id: string;
  schema: JsonSchema;
  source_operation: number;
  source_port: string;
  pref_label?: string;
  definition?: string;
};

export type WorkflowSubgraphDefinition = {
  id: string;
  version: number;
  input_node_position?: WorkflowPosition;
  output_node_position?: WorkflowPosition;
  inputs: WorkflowSubgraphInputDefinition[];
  outputs: WorkflowSubgraphOutputDefinition[];
  operations: WorkflowOperationDefinition[];
  connections: WorkflowConnectionDefinition[];
  control_connections?: WorkflowControlConnectionDefinition[];
  subgraph_calls?: WorkflowSubgraphCallDefinition[];
  for_each_calls?: WorkflowForEachCallDefinition[];
  conditional_calls?: WorkflowConditionalCallDefinition[];
};

export type WorkflowSubgraphCallDefinition = {
  id: number;
  subgraph_id: string;
  version: number;
  position?: WorkflowPosition;
};

export type WorkflowForEachCallDefinition = {
  id: number;
  subgraph_id: string;
  version: number;
  max_iterations: number;
  max_work_items: number;
  empty_input_policy: 'fail';
  key_field?: string;
  key_values?: string[];
  position?: WorkflowPosition;
};

export type WorkflowConditionalCallDefinition = {
  id: number;
  condition: { source_operation: number; source_port: string };
  position?: WorkflowPosition;
};

export type WorkflowControlConnectionDefinition = {
  source_operation: number;
  source_port: 'next' | 'true' | 'false';
  target_operation: number;
  target_port: 'execution';
};

/** Portable workflow definition. Runtime execution data is persisted separately by the service. */
export type WorkflowDefinition = {
  metadata: WorkflowMetadata;
  operations: WorkflowOperationDefinition[];
  connections: WorkflowConnectionDefinition[];
  subgraphs?: WorkflowSubgraphDefinition[];
  subgraph_calls?: WorkflowSubgraphCallDefinition[];
  conditional_calls?: WorkflowConditionalCallDefinition[];
  control_connections?: WorkflowControlConnectionDefinition[];
  for_each_calls?: WorkflowForEachCallDefinition[];
};

export type WorkflowDemoMetadata = {
  id: string;
  name: string;
  description: string;
  use_case?: string;
  plugin?: string;
  version?: number;
  workflow: WorkflowDefinition;
  [key: string]: JsonValue | WorkflowDefinition | undefined;
};

export type WorkflowMetadata = Record<string, JsonValue> & {
  name: string;
  description: string;
  schema_version: 3;
  workflow_id: string;
  version: number;
  definition_revision: number;
};

export type WorkflowDiagnostic = { message: string };

export type WorkflowDefinitionResponse = {
  workflow: WorkflowDefinition;
  valid: boolean;
  diagnostics: WorkflowDiagnostic[];
};

/** JSON Schema subset used for parameters, table inputs, and result contracts. */
export type JsonSchema = {
  type?: string | string[];
  title?: string;
  description?: string;
  format?: string;
  enum?: JsonValue[];
  default?: JsonValue;
  items?: JsonSchema;
  properties?: Record<string, JsonSchema>;
  required?: string[];
  additionalProperties?: boolean | JsonSchema;
  [extension: string]: JsonValue | JsonSchema | JsonSchema[] | undefined;
};

export type DuckDbPrimitiveType =
  | 'null'
  | 'boolean'
  | 'tinyint'
  | 'smallint'
  | 'integer'
  | 'bigint'
  | 'hugeint'
  | 'utinyint'
  | 'usmallint'
  | 'uinteger'
  | 'ubigint'
  | 'float'
  | 'double'
  | 'decimal'
  | 'date'
  | 'time'
  | 'timestamp'
  | 'interval'
  | 'uuid'
  | 'varchar'
  | 'blob'
  | 'list'
  | 'struct'
  | 'map'
  | 'union'
  | 'unknown';

/** A column contract is the connection vocabulary for native extraction and plot nodes. */
export type TableColumnContract = {
  asset_id?: string;
  name: string;
  label?: string;
  type?: string;
  primitive_type: DuckDbPrimitiveType;
  duckdb_type?: string;
  nullable?: boolean;
  description?: string;
  items?: JsonSchema;
  element?: TableColumnContract;
  fields?: TableColumnContract[];
};

export type TableContract = {
  asset_id?: string;
  table_contract_name: string;
  label?: string;
  resource_id?: string;
  module_id?: string;
  plugin?: string;
  description?: string;
  columns: TableColumnContract[];
  /** Columns that the runtime may index for navigation and row selection. */
  navigation_columns?: string[];
};

export type CapabilityParameter = {
  asset_id?: string;
  name: string;
  label?: string;
  description?: string;
  required?: boolean;
  extensions?: string[];
  path_kind?: 'file' | 'file-output' | 'directory' | 'file-or-directory';
  directory_extensions?: string[];
  schema: JsonSchema;
  default?: JsonValue;
  semantic_type?: string;
  semantic_contract?: string;
  output_context_kind?: 'label' | 'definition';
  output_context_port?: string;
};

export type CapabilityInterface = {
  category?: string;
  invocation_model?: string;
  requires_connection?: boolean;
  guidance?: string;
  next_operations?: string[];
};

export type CapabilityEffects = {
  mutates_project?: boolean;
  reads?: string[] | TableContract[];
  writes?: string[] | TableContract[];
  conditional_reads?: string[] | TableContract[];
};

export type CapabilityPort = {
  id: string;
  asset_id?: string;
  resource_id?: string;
  label: string;
  description?: string;
  direction: 'input' | 'output';
  required?: boolean;
  multiple?: boolean;
  cardinality?: 'one' | 'many';
  accepts?: Array<'method' | 'result' | 'table' | 'scalar' | 'column' | 'plot' | 'project' | 'execution'>;
  table?: TableContract;
  schema?: JsonSchema;
  semantic_contract?: string;
  representations?: string[];
  optional?: boolean;
};

export type OntologyTerm = {
  resource_id: string;
  asset_id?: string;
  plugin: string;
  kind: 'class' | 'property' | 'parameter' | 'result' | 'field';
  label: string;
  definition: string;
  types: string[];
  parents: string[];
  domains: string[];
  ranges: string[];
  schema?: JsonSchema;
};

export type OperationCanvasCapability = {
  node_kind: 'operation';
  outputs_to_canvas: true;
  icon?: string;
  input_ports?: CapabilityPort[];
  connection_guidance?: string;
  supports_preview?: boolean;
  supports_plot?: boolean;
};

/** Methods are workflow nodes only: they chain with methods and never emit canvas data. */
export type MethodWorkflowCapability = {
  node_kind: 'method';
  outputs_to_canvas: false;
  chainable: true;
  icon?: string;
  input_ports?: CapabilityPort[];
  connection_guidance?: string;
};

export type CanvasCapability = OperationCanvasCapability | MethodWorkflowCapability;

export type BackendCapabilityBase = {
  asset_id: string;
  canonical_id: string;
  plugin: string;
  plugin_label?: string;
  plugin_short_label?: string;
  label: string;
  definition: string;
  interface: CapabilityInterface;
  execution_effect?: string;
  interface_guidance?: string;
  executable?: boolean;
  exposed?: boolean;
  parameters: CapabilityParameter[];
  result: { id?: string; schema?: JsonSchema };
  effects: CapabilityEffects;
  module_id?: string;
  module_label?: string;
  module_short_label?: string;
  canvas?: CanvasCapability;
  /** Native catalogue port names returned by the service capability endpoint. */
  inputs?: CapabilityPort[];
  outputs?: CapabilityPort[];
  input_ports?: CapabilityPort[];
  output_ports?: CapabilityPort[];
  project_entry?: boolean;
  operation_role?: string;
  variable_action?: string;
  operation_class?: string;
  inherit_input_context?: boolean;
};

export type OperationCapability = BackendCapabilityBase & {
  kind: 'operation';
  mcp?: { name: string; input_schema: JsonSchema };
  method_schema?: never;
  single_occurrence?: never;
};

/** Control-plane API commands are not workflow/data-processing operations. */
export type ApiCommandCapability = BackendCapabilityBase & {
  kind: 'command';
  mcp?: { name: string; input_schema: JsonSchema };
  method_schema?: JsonSchema;
  single_occurrence?: never;
};

export type MethodCapability = BackendCapabilityBase & {
  kind: 'method';
  method_schema?: JsonSchema;
  single_occurrence?: boolean;
  mcp?: never;
};

export type BackendCapability = OperationCapability | ApiCommandCapability | MethodCapability;

export function isOperationCapability(capability: BackendCapability): capability is OperationCapability {
  return capability.kind === 'operation';
}

export function isMethodCapability(capability: BackendCapability): capability is MethodCapability {
  return capability.kind === 'method';
}

/** Frontend-owned nodes consume typed table columns without pretending to be backend operations. */
export type FrontendNodeCapability = {
  source: 'frontend';
  canonical_id: string;
  node_kind: 'extract' | 'plot';
  label: string;
  definition: string;
  accepted_primitives: DuckDbPrimitiveType[];
  input_ports: CapabilityPort[];
  output_ports: CapabilityPort[];
  plugin?: string;
  plot?: { chart_type: string; input_result_types: string[]; required_columns?: string[] };
};

export type CapabilityIndexModule = {
  plugin: string;
  module_id: string;
};

export type CapabilityIndexResponse = {
  protocol_version: string;
  plugins: string[];
  modules: CapabilityIndexModule[];
};

export type CapabilityModulesResponse = {
  plugin: string;
  modules: string[];
};

/** Lightweight operation metadata returned by filtered discovery. */
export type CapabilityOperationSummary = Pick<
  BackendCapabilityBase,
  'canonical_id' | 'label' | 'plugin' | 'plugin_label' | 'module_id' | 'module_label' | 'definition'
>;

export type CapabilityOperationsRequest = {
  plugin: string;
  module?: string;
  search?: string;
  includeSchema?: boolean;
};

export type ServiceCapabilities = {
  protocol_version: string;
  ontology_terms: OntologyTerm[];
  /** The current endpoint name is retained; entries are separated by `kind`. */
  operations: BackendCapability[];
  methods?: MethodCapability[];
  plugins?: string[];
  tables?: TableContract[];
  frontend_nodes?: FrontendNodeCapability[];
  endpoints: string[];
};

export type DependencyDescriptor = {
  id: string;
  label: string;
  version: string;
  kind: string;
  required_by?: string[];
  managed_path: string;
  installable: boolean;
  network_required: boolean;
  available?: boolean;
};

export type DependencyInstallResult = {
  dependency_id: string;
  status: string;
  path?: string;
  message?: string;
};
