import {
  Component,
  memo,
  type CSSProperties,
  type ErrorInfo,
  type FormEvent,
  type ReactNode,
  useEffect,
  useMemo,
  useRef,
  useState,
} from 'react';
import { createPortal } from 'react-dom';
import logo from '../assets/streamfind.png';
import {
  blendPluginColors,
  normalizePluginId,
  pluginClassName,
  pluginColor,
} from '../framework/theme/pluginColors';

import WorkflowCanvas from './WorkflowCanvas';
import { ProjectFolderPicker } from './ProjectFolderPicker';
import { NotificationToasts } from './NotificationCenter';
import { installOverlayStack } from './overlayStack';
import { streamfindApiClient, type ProjectSession, type ServiceState } from '../framework/backend/streamfindApiClient';
import type {
  BackendCapability,
  CapabilityPort,
  CapabilityParameter,
  JsonSchema,
  OntologyTerm,
  ServiceCapabilities,
  ServiceSession,
  TableColumnContract,
  TableContract,
  WorkflowState,
  WorkflowDemoMetadata,
  WorkflowDefinition,
  SchedulerSettingsSnapshot,
} from '../framework/backend/protocol';
import { notifyApp } from '../framework/notifications/notificationBus';
import {
  projectContainerPath,
  navigateHash,
  palettes,
  projectNameFromPath,
  routeFromHash,
  styles,
  uniqueSessionId,
  type Palette,
  type Style,
} from './shell/appShellModel';

type ThemeMode = 'light' | 'dark';

function initialTheme(): ThemeMode {
  const stored = localStorage.getItem('streamfind.theme');
  if (stored === 'dark' || stored === 'light') return stored;
  return typeof window.matchMedia === 'function' && window.matchMedia('(prefers-color-scheme: dark)').matches
    ? 'dark'
    : 'light';
}
type WorkflowSummary = {
  operationCount?: number;
  revision?: number;
  state: WorkflowState;
  artifactCount?: number;
  plugins?: string[];
};
const defaultWorkflowMetadata = {
  name: 'Untitled workflow',
  description: 'Describe the purpose of this workflow.',
} satisfies Record<string, string>;
const defaultWorkflowMetadataText = JSON.stringify(defaultWorkflowMetadata, null, 2);
const recentProjectDiagnostics = new Map<string, number>();

function notifyProjectDiagnostics(project: Partial<ProjectSession>): void {
  for (const diagnostic of project.diagnostics ?? []) {
    if (diagnostic.severity !== 'warning' || !diagnostic.message) continue;
    const key = `${project.session_id ?? 'unknown'}:${diagnostic.code}:${diagnostic.message}`;
    const now = Date.now();
    if (now - (recentProjectDiagnostics.get(key) ?? 0) < 5000) continue;
    recentProjectDiagnostics.set(key, now);
    notifyApp({ kind: 'warning', message: diagnostic.message });
  }
}

function requireWorkflowMetadata(value: unknown): Record<string, unknown> {
  if (!value || typeof value !== 'object' || Array.isArray(value))
    throw new Error('Workflow metadata must be a JSON object.');
  const metadata = value as Record<string, unknown>;
  if (typeof metadata.name !== 'string' || !metadata.name.trim())
    throw new Error('Workflow metadata requires a non-empty name.');
  if (typeof metadata.description !== 'string' || !metadata.description.trim())
    throw new Error('Workflow metadata requires a non-empty description.');
  return metadata;
}
type OntologyEntry = {
  id: string;
  aliases?: string[];
  label: string;
  kind: 'table' | 'operation' | 'api-command' | 'method' | 'parameter' | 'field' | 'result' | 'class' | 'property';
  definition: string;
  table?: TableContract;
  capability?: BackendCapability;
  column?: TableColumnContract;
  parentId?: string;

  parameter?: CapabilityParameter;
  usages?: string[];
  type?: string;
  term?: OntologyTerm;
};

function workflowPluginClass(operation: string): string {
  return pluginClassName(operation.split('.')[0]);
}

function ontologyEntries(capabilities: ServiceCapabilities): OntologyEntry[] {
  const entries = new Map<string, OntologyEntry>();
  const normalizeColumn = (column: TableColumnContract): TableColumnContract => {
    const type = (column.type || '').toLowerCase();
    const storage = (column.duckdb_type || '').toLowerCase();
    const primitive = column.primitive_type && column.primitive_type !== 'unknown' ? column.primitive_type : undefined;
    const inferred =
      type === 'real' || type === 'number' || (!type && (storage === 'double' || storage === 'float'))
        ? 'double'
        : type === 'integer' || (!type && storage.includes('int'))
          ? 'integer'
          : type === 'boolean' || (!type && storage === 'boolean')
            ? 'boolean'
            : type === 'timestamp' || (!type && (storage.includes('timestamp') || storage === 'date'))
              ? 'timestamp'
              : type === 'json' || type === 'object' || (!type && storage === 'struct')
                ? 'struct'
                : type === 'array' || (!type && storage === 'list')
                  ? 'list'
                  : 'varchar';
    const normalized = { ...column, primitive_type: primitive || inferred };
    if (!normalized.element && column.items) normalized.element = schemaColumn('item', column.items, true);
    return normalized;
  };
  const schemaColumn = (name: string, schema: JsonSchema, required: boolean): TableColumnContract => {
    const type = Array.isArray(schema.type) ? schema.type[0] : schema.type;
    const storageType = typeof schema.duckdb_type === 'string' ? schema.duckdb_type : undefined;
    const primitiveType =
      type === 'number' || type === 'real' || type === 'float' || type === 'double'
        ? 'double'
        : type === 'boolean'
          ? 'boolean'
          : type === 'integer'
            ? 'integer'
            : type === 'timestamp' || type === 'date'
              ? 'timestamp'
              : type === 'array'
                ? 'list'
        : type === 'object' || type === 'json'
                  ? 'struct'
                  : type === 'string'
                    ? 'varchar'
                    : 'unknown';
    const column: TableColumnContract = {
      asset_id:
        typeof schema['x-streamfind-asset-id'] === 'string' ? schema['x-streamfind-asset-id'] : undefined,
      name,
      label: typeof schema.title === 'string' ? schema.title : undefined,
      type,
      primitive_type: primitiveType,
      duckdb_type: storageType || primitiveType,
      nullable: !required,
      description: schema.description,
    };
    if (type === 'array' && schema.items) {
      column.element = schemaColumn('item', schema.items, true);
    }
    if ((type === 'object' || type === 'json') && schema.properties) {
      column.fields = Object.entries(schema.properties).map(([fieldName, fieldSchema]) =>
        schemaColumn(fieldName, fieldSchema as JsonSchema, (schema.required || []).includes(fieldName)),
      );
    }
    return column;
  };
  const tableFromPort = (port: CapabilityPort): TableContract | undefined => {
    if (port.table) return port.table;
    if (port.schema?.type !== 'table' || !port.schema.properties) return undefined;
    const required = new Set(port.schema.required || []);
    return {
      asset_id:
        typeof port.schema['x-streamfind-asset-id'] === 'string'
          ? port.schema['x-streamfind-asset-id']
          : undefined,
      table_contract_name: port.id,
      label: port.schema.title,
      description: port.schema.description,
      columns: Object.entries(port.schema.properties).map(([name, schema]) =>
        schemaColumn(name, schema as JsonSchema, required.has(name)),
      ),
    };
  };
  const tableFromParameter = (parameter: CapabilityParameter): TableContract | undefined => {
    if (parameter.schema.type !== 'table' || !parameter.schema.properties) return undefined;
    const required = new Set(parameter.schema.required || []);
    return {
      asset_id:
        typeof parameter.schema['x-streamfind-asset-id'] === 'string'
          ? parameter.schema['x-streamfind-asset-id']
          : undefined,
      table_contract_name: parameter.name,
      label: parameter.schema.title,
      description: parameter.description,
      columns: Object.entries(parameter.schema.properties).map(([name, schema]) =>
        schemaColumn(name, schema as JsonSchema, required.has(name)),
      ),
    };
  };
  const addTable = (table: TableContract | undefined) => {
    if (!table?.table_contract_name) return;
    const existing = entries.get(table.table_contract_name);
    if (existing?.table) {
      const columns = new Map(existing.table.columns.map((column) => [column.name, column]));
      table.columns.forEach((column) => {
        const normalized = normalizeColumn(column);
        columns.set(normalized.name, { ...columns.get(normalized.name), ...normalized });
      });
      existing.table = { ...existing.table, ...table, columns: [...columns.values()] };
      existing.id = table.asset_id || table.resource_id || existing.id;
      existing.aliases = Array.from(
        new Set([...(existing.aliases || []), table.table_contract_name, table.resource_id || ''].filter(Boolean)),
      );
      existing.label = table.label || existing.label;
      if (!existing.definition || existing.definition === 'Ontology table contract.')
        existing.definition = table.description || existing.definition;
      return;
    }
    entries.set(table.table_contract_name, {
      id: table.asset_id || table.resource_id || table.table_contract_name,
      aliases: [table.table_contract_name, table.resource_id].filter((value): value is string => Boolean(value)),
      label: table.label || table.table_contract_name,
      kind: 'table',
      definition: table.description || 'Ontology table contract.',
      table: { ...table, columns: (table.columns || []).map(normalizeColumn) },
    });
  };
  const addTableContracts = (value: string[] | TableContract[] | undefined) => {
    if (Array.isArray(value)) value.filter((item): item is TableContract => typeof item !== 'string').forEach(addTable);
  };
  capabilities.tables?.forEach(addTable);
  capabilities.operations.forEach((capability) => {
    addTableContracts(capability.effects.reads);
    addTableContracts(capability.effects.writes);
    addTableContracts(capability.effects.conditional_reads);

    [
      ...(capability.canvas?.input_ports || []),
      ...(capability.input_ports || []),
      ...(capability.inputs || []),
    ].forEach((port) => addTable(tableFromPort(port)));
    [
      ...((capability.canvas as { output_ports?: CapabilityPort[] } | undefined)?.output_ports || []),
      ...(capability.output_ports || []),
      ...(capability.outputs || []),
    ].forEach((port) => addTable(tableFromPort(port)));
  });
  const tableEntries = [...entries.values()];

  const operationEntries = capabilities.operations.map((capability) => ({
    id: capability.asset_id || capability.canonical_id,
    aliases: [capability.canonical_id, capability.asset_id].filter((value): value is string => Boolean(value)),
    label: capability.label,
    kind:
      capability.kind === 'command'
        ? ('api-command' as const)
        : capability.kind === 'method'
          ? ('method' as const)
          : ('operation' as const),
    definition: capability.definition,
    capability,
  }));
  const parameterMap = new Map<string, OntologyEntry>();
  capabilities.operations.forEach((capability) => {
    capability.parameters.forEach((parameter) => {
      const parameterKey = parameter.asset_id || `${capability.plugin}.${parameter.name}`;
      const existing = parameterMap.get(parameterKey);
      if (existing) {
        existing.usages = [...(existing.usages || []), capability.label];
      } else {
        parameterMap.set(parameterKey, {
          id: parameter.asset_id || parameter.name,
          aliases: [parameter.name, parameter.asset_id].filter((value): value is string => Boolean(value)),
          label: parameter.label || parameter.name,
          kind: 'parameter',
          definition: parameter.description || 'Ontology parameter.',
          parameter,
          table: tableFromParameter(parameter),
          usages: [capability.label],
        });
      }
    });
  });
  const parameterEntries = [...parameterMap.values()];
  const portEntries = new Map<string, OntologyEntry>();
  capabilities.operations.forEach((capability) => {
    const ports = [
      ...(capability.canvas?.input_ports || []),
      ...(capability.input_ports || []),
      ...(capability.inputs || []),
      ...((capability.canvas as { output_ports?: CapabilityPort[] } | undefined)?.output_ports || []),
      ...(capability.output_ports || []),
      ...(capability.outputs || []),
    ];
    ports.forEach((port) => {
      const schemaAssetId = typeof port.schema?.['x-streamfind-asset-id'] === 'string'
        ? port.schema['x-streamfind-asset-id']
        : undefined;
      const id = port.table?.asset_id || port.asset_id || schemaAssetId || port.resource_id || port.semantic_contract || port.table?.table_contract_name || port.id;
      const table = tableFromPort(port);
      const type = port.schema?.type ? String(port.schema.type) : undefined;
      if (!portEntries.has(id) && !entries.has(id)) {
        portEntries.set(id, {
          id,
          aliases: [port.table?.table_contract_name, port.resource_id, port.semantic_contract].filter(
            (value): value is string => Boolean(value),
          ),
      label: port.label || port.table?.table_contract_name || id,
          kind: 'result',
          definition: port.description || port.table?.description || port.schema?.description || 'Ontology port contract.',
          table,
          type: type || 'value',
        });
      }
    });
  });

  const columnEntries = new Map<string, OntologyEntry>();
  const addColumnEntries = (column: TableColumnContract, table: TableContract) => {
    const parentId = table.asset_id || table.table_contract_name;
    const id = column.asset_id || `${parentId}.${column.name}`;
    if (!columnEntries.has(id)) {
      columnEntries.set(id, {
        id,
        aliases: [column.name, `${table.table_contract_name}.${column.name}`],
        label: column.label || column.name,
        kind: 'field',
        definition: column.description || `Column “${column.name}” in this table contract.`,
        column,
        parentId,
      });
    }
    if (column.element) addColumnEntries(column.element, table);
    column.fields?.forEach((field) => addColumnEntries(field, table));
  };
  tableEntries.forEach((entry) => {
    const table = entry.table;
    if (table) table.columns.forEach((column) => addColumnEntries(column, table));
  });

  const all = new Map<string, OntologyEntry>(
      [...tableEntries, ...columnEntries.values(), ...operationEntries, ...parameterEntries, ...portEntries.values()].map((entry) => [
        entry.id,
        entry,
      ]),
  );
  for (const term of capabilities.ontology_terms || []) {
    const id = term.asset_id || term.resource_id;
    const existing = all.get(id) || all.get(term.resource_id);
    if (existing && existing.id !== id) all.delete(existing.id);
    all.set(id, {
      ...existing,
      id,
      aliases: [...new Set([term.resource_id, term.asset_id, ...(existing?.aliases || [])].filter(
        (value): value is string => Boolean(value),
      ))],
      label: term.label || existing?.label || id,
      kind: existing?.table ? 'table' : term.kind,
      definition: term.definition || existing?.definition || 'No definition declared.',
      type: term.schema ? schemaTypeLabel(term.schema) : existing?.type,
      term,
    });
  }
  return [...all.values()];
}

function columnType(column: TableColumnContract): string {
  if (column.type && column.type.toLowerCase() !== 'unknown') {
    if (column.type.toLowerCase() === 'array' && column.element) return `array<${columnType(column.element)}>`;
    return column.type.toLowerCase() === 'json' ? 'JSON' : column.type;
  }
  if (column.duckdb_type && column.duckdb_type.toLowerCase() !== 'unknown') return column.duckdb_type;
  if (column.primitive_type && column.primitive_type.toLowerCase() !== 'unknown') return column.primitive_type;
  return 'value';
}

function schemaTypeLabel(schema: JsonSchema): string {
  const type = Array.isArray(schema.type) ? schema.type.join(' | ') : schema.type || 'value';
  if (type === 'array' && schema.items) return `array<${schemaTypeLabel(schema.items)}>`;
  return type;
}

function OntologyTermLink({
  term,
  onOpenTerm,
  children,
}: {
  term: string;
  onOpenTerm: (term: string) => void;
  children: ReactNode;
}) {
  return (
    <button type="button" className="sf-ontology-entry-link sf-ontology-detail-link" onClick={() => onOpenTerm(term)}>
      {children}
    </button>
  );
}

function OntologyColumn({
  column,
  depth = 0,
  parentId,
  onOpenTerm,
  onOpenColumn,
}: {
  column: TableColumnContract;
  depth?: number;
  parentId?: string;
  onOpenTerm: (term: string) => void;
  onOpenColumn: (column: TableColumnContract, parentId?: string) => void;
}) {
  return (
    <li style={{ marginLeft: depth * 14 }}>
      <strong>
        <button
          type="button"
          className="sf-ontology-entry-link sf-ontology-detail-link"
          onClick={() => onOpenColumn(column, parentId)}
        >
          {column.name === 'item' ? column.label || 'array item' : column.name}
        </button>
      </strong>
      <span>
        {columnType(column)}
        {column.nullable !== undefined ? ` · ${column.nullable ? 'nullable' : 'required'}` : ''}
        {` · ${column.description || `Column “${column.name}” in this table contract.`}`}
      </span>
      {column.asset_id ? (
        <small>
          <OntologyTermLink term={column.asset_id} onOpenTerm={onOpenTerm}>
            {column.asset_id}
          </OntologyTermLink>
        </small>
      ) : null}
      {column.element ? (
        <ul>
          <OntologyColumn
            column={column.element}
            depth={depth + 1}
            parentId={parentId}
            onOpenTerm={onOpenTerm}
            onOpenColumn={onOpenColumn}
          />
        </ul>
      ) : null}
      {column.fields?.length ? (
        <ul>
          {column.fields.map((field) => (
            <OntologyColumn
              key={field.name}
              column={field}
              depth={depth + 1}
              parentId={parentId}
              onOpenTerm={onOpenTerm}
              onOpenColumn={onOpenColumn}
            />
          ))}
        </ul>
      ) : null}
    </li>
  );
}

function OntologyCapabilityDetails({
  capability,
  onOpenTerm,
}: {
  capability: BackendCapability;
  onOpenTerm: (term: string) => void;
}) {
  const uniquePorts = (ports: CapabilityPort[]) =>
    [...new Map(ports.map((port) => [port.id, port])).values()];
  const inputs = uniquePorts([
    ...(capability.canvas?.input_ports || []),
    ...(capability.input_ports || []),
    ...(capability.inputs || []),
  ]);
  const outputs = uniquePorts([
    ...((capability.canvas as { output_ports?: CapabilityPort[] } | undefined)?.output_ports || []),
    ...(capability.output_ports || []),
    ...(capability.outputs || []),
  ]);
  const portLabel = (port: CapabilityPort) => port.label || port.table?.table_contract_name || port.id;
  const portTerm = (port: CapabilityPort) => port.asset_id || port.resource_id || port.table?.table_contract_name || port.semantic_contract || port.id;
  return (
    <>
      {capability.parameters.length ? (
        <section>
          <h3>Parameters</h3>
          {capability.parameters.map((parameter) => (
            <div className="sf-ontology-detail" key={parameter.name}>
              <strong>
                <OntologyTermLink term={parameter.asset_id || parameter.name} onOpenTerm={onOpenTerm}>
                  {parameter.label || parameter.name}
                </OntologyTermLink>
              </strong>
              <span>{parameter.description || 'No definition.'}</span>
              <small>
                type: {schemaTypeLabel(parameter.schema)}
                {parameter.default !== undefined ? ` · default: ${JSON.stringify(parameter.default)}` : ''}
              </small>
            </div>
          ))}
        </section>
      ) : null}
      {inputs.length ? (
        <section>
          <h3>Inputs</h3>
          {inputs.map((port) => (
            <div className="sf-ontology-detail" key={port.id}>
              <strong>
                <OntologyTermLink term={portTerm(port)} onOpenTerm={onOpenTerm}>
                  {portLabel(port)}
                </OntologyTermLink>
              </strong>
              <span>{port.description || port.table?.description || port.schema?.description || 'No definition declared.'}</span>
              <small>
                type: {port.schema ? schemaTypeLabel(port.schema) : 'value'}
                {port.table ? ` · ${port.table.table_contract_name}` : ''}
              </small>
            </div>
          ))}
        </section>
      ) : null}
      {outputs.length ? (
        <section>
          <h3>Outputs</h3>
          {outputs.map((port) => (
            <div className="sf-ontology-detail" key={port.id}>
              <strong>
                <OntologyTermLink term={portTerm(port)} onOpenTerm={onOpenTerm}>
                  {portLabel(port)}
                </OntologyTermLink>
              </strong>
              <span>{port.description || port.table?.description || port.schema?.description || 'No definition declared.'}</span>
              <small>
                type: {port.schema ? schemaTypeLabel(port.schema) : 'value'}
                {port.table ? ` · ${port.table.table_contract_name}` : ''}
              </small>
            </div>
          ))}
        </section>
      ) : null}
    </>
  );
}

export function OntologyWiki({
  capabilities,
  initialTerm,
  onClose,
}: {
  capabilities: ServiceCapabilities;
  initialTerm?: string;
  onClose: () => void;
}) {
  const entries = useMemo(() => ontologyEntries(capabilities), [capabilities]);
  const [query, setQuery] = useState(initialTerm || '');
  const [filterOpen, setFilterOpen] = useState(false);
  const [semanticClass, setSemanticClass] = useState('');
  const [includeSubclasses, setIncludeSubclasses] = useState(true);
  const [selectedId, setSelectedId] = useState(
    (initialTerm && (entries.find((entry) => entry.id === initialTerm) ||
      entries.find((entry) => entry.aliases?.includes(initialTerm)))?.id) || initialTerm || entries[0]?.id || '',
  );
  const [selectedColumn, setSelectedColumn] = useState<{ column: TableColumnContract; parentId?: string } | null>(null);
  const [history, setHistory] = useState<string[]>([]);
  const resolveEntry = (term: string) =>
    entries.find((entry) => entry.id === term) || entries.find((entry) => entry.aliases?.includes(term));
  const classIncludes = (entry: OntologyEntry, target: string, visited = new Set<string>()): boolean => {
    if (visited.has(entry.id)) return false;
    visited.add(entry.id);
    if (entry.id === target || entry.aliases?.includes(target)) return true;
    return (entry.term?.parents || []).some((parent) => {
      const parentEntry = resolveEntry(parent);
      return parentEntry ? classIncludes(parentEntry, target, visited) : parent === target;
    });
  };
  const termLinks = (terms: string[]) => terms.map((term, index) => (
    <span key={term}>{index ? ', ' : ''}<OntologyTermLink term={term} onOpenTerm={selectTerm}>
      {resolveEntry(term)?.label || term}
    </OntologyTermLink></span>
  ));
  const selectTerm = (term: string) => {
    setSelectedColumn(null);
    const resolvedId = resolveEntry(term)?.id || term;
    if (resolvedId === selectedId) return;
    if (selectedId) setHistory((items) => [...items, selectedId]);
    setSelectedId(resolvedId);
  };
  const selectColumn = (column: TableColumnContract, parentId?: string) => setSelectedColumn({ column, parentId });
  const goBack = () => {
    const previous = history.at(-1);
    if (!previous) return;
    setHistory((items) => items.slice(0, -1));
    setSelectedId(previous);
  };
  const classes = entries.filter((entry) => entry.kind === 'class' && entry.term);
  const classById = new Map<string, OntologyEntry>();
  for (const entry of classes) {
    classById.set(entry.id, entry);
    for (const alias of entry.aliases || []) classById.set(alias, entry);
  }
  const isSubclass = (entry: OntologyEntry, target: string, visited = new Set<string>()): boolean => {
    if (visited.has(entry.id)) return false;
    visited.add(entry.id);
    if (entry.id === target) return true;
    return (entry.term?.parents || []).some((parent) => {
      const parentClass = classById.get(parent);
      return parentClass ? isSubclass(parentClass, target, visited) : false;
    });
  };
  const entryClasses = (entry: OntologyEntry): OntologyEntry[] => {
    if (entry.kind === 'class') return [entry];
    const ids = entry.capability?.operation_class
      ? [entry.capability.operation_class]
      : [...(entry.term?.types || [])];
    if (entry.kind === 'api-command') ids.push('https://streamfind.dev/vocabulary#api_command');
    if (entry.kind === 'method') ids.push('https://streamfind.dev/vocabulary#method');
    return ids.map((id) => classById.get(id)).filter((item): item is OntologyEntry => Boolean(item));
  };
  const searchWords = query.trim().toLowerCase().split(/\s+/).filter(Boolean);
  const filtered = entries.filter((entry) => {
    const semanticTypes = entryClasses(entry);
    if (semanticClass && !semanticTypes.some((type) =>
      includeSubclasses ? isSubclass(type, semanticClass) : type.id === semanticClass)) return false;
    const searchable = `${entry.id} ${entry.aliases?.join(' ') || ''} ${entry.kind} ${entry.term?.plugin || ''} ${entry.capability?.plugin || ''} ${entry.capability?.module_id || ''} ${entry.capability?.variable_action || ''} ${semanticTypes.map((type) => type.label).join(' ')} ${entry.label} ${entry.definition}`.toLowerCase();
    return searchWords.every((word) => searchable.includes(word));
  });
  const operationClass = 'https://streamfind.dev/vocabulary#operation';
  const operationClasses = classes.filter((entry) => isSubclass(entry, operationClass))
    .sort((a, b) => a.id === operationClass ? -1 : b.id === operationClass ? 1 : a.label.localeCompare(b.label));
  const otherClasses = classes.filter((entry) => !isSubclass(entry, operationClass))
    .sort((a, b) => a.label.localeCompare(b.label));
  const selected = resolveEntry(selectedId);
  return (
    <section className="sf-ontology-wiki" aria-label="Ontology wiki">
      <header className="sf-ontology-wiki-header">
        <div>
          <h1>Search the streamfind semantic catalogue</h1>
        </div>
        <div className="sf-ontology-wiki-header-actions">
          <button
            type="button"
            className="sf-icon-button"
            aria-label="Go back in ontology wiki"
            onClick={goBack}
            disabled={!history.length}
          >
            <i className="fa-solid fa-arrow-left" />
          </button>
          <button type="button" className="sf-icon-button" aria-label="Close ontology wiki" onClick={onClose}>
            <i className="fa-solid fa-xmark" />
          </button>
        </div>
      </header>
      <div className="sf-ontology-wiki-body">
        <aside className="sf-ontology-wiki-index">
          <div className="sf-ontology-search-row">
            <input
              value={query}
              onChange={(event) => setQuery(event.target.value)}
              placeholder="Search semantic assets"
              aria-label="Search semantic assets"
            />
            <button type="button" className={`sf-ontology-filter-button ${semanticClass ? 'active' : ''}`}
              aria-label="Filter by semantic class" aria-expanded={filterOpen} onClick={() => setFilterOpen(!filterOpen)}>
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="1.8" aria-hidden="true">
                <path d="M4 6h16M7 12h10M10 18h4" strokeLinecap="round" />
              </svg>
            </button>
          </div>
          {filterOpen ? (
            <div className="sf-ontology-filter-panel">
              <label htmlFor="ontology-class-filter">Semantic class</label>
              <select id="ontology-class-filter" value={semanticClass} onChange={(event) => setSemanticClass(event.target.value)}>
                <option value="">All classes</option>
                <optgroup label="Operations">
                  {operationClasses.map((entry) => <option key={entry.id} value={entry.id}>{entry.label}</option>)}
                </optgroup>
                <optgroup label="Other classes">
                  {otherClasses.map((entry) => <option key={entry.id} value={entry.id}>{entry.label}</option>)}
                </optgroup>
              </select>
              <label className="sf-ontology-filter-check">
                <input type="checkbox" checked={includeSubclasses} onChange={(event) => setIncludeSubclasses(event.target.checked)} />
                Include subclasses
              </label>
              {semanticClass ? <button type="button" className="sf-ontology-filter-clear" onClick={() => setSemanticClass('')}>Clear filter</button> : null}
            </div>
          ) : null}
          <div className="sf-ontology-wiki-count">{filtered.length} assets
            {semanticClass ? ` · ${classById.get(semanticClass)?.label || semanticClass}` : ''}</div>
          {filtered.map((entry) => (
            <button
              key={entry.id}
              type="button"
              className={`sf-ontology-entry-link ${entry.id === selected?.id ? 'active' : ''}`}
              onClick={() => selectTerm(entry.id)}
            >
              <strong>{entry.label}</strong>
              <small>
                {entry.kind} · {entry.id}
              </small>
            </button>
          ))}
        </aside>
        <article className="sf-ontology-wiki-entry">
          {selectedColumn ? (
            <>
              <span className="sf-eyebrow">table column</span>
              <h2>{selectedColumn.column.name}</h2>
              <code>
                {selectedColumn.column.asset_id ||
                  (selectedColumn.parentId
                    ? `${selectedColumn.parentId}.${selectedColumn.column.name}`
                    : selectedColumn.column.name)}
              </code>
              <p>
                {selectedColumn.column.description || `Column “${selectedColumn.column.name}” in this table contract.`}
              </p>
              <div className="sf-ontology-type">
                type: {columnType(selectedColumn.column)}
                {selectedColumn.column.nullable !== undefined
                  ? ` · ${selectedColumn.column.nullable ? 'nullable' : 'required'}`
                  : ''}
              </div>
            </>
          ) : selected ? (
            <>
              <span className="sf-eyebrow">{selected.kind}</span>
              <h2>{selected.kind === 'field' && selected.column ? selected.column.name : selected.label}</h2>
              <code>{selected.id}</code>
              <p>{selected.definition}</p>
              {selected.term ? (
                <section>
                  <h3>Semantic definition</h3>
                  <div className="sf-ontology-type">Provider · {selected.term.plugin}</div>
                  {selected.term.parents.length ? <div className="sf-ontology-type">Parent classes · {termLinks(selected.term.parents)}</div> : null}
                  {selected.term.domains.length ? <div className="sf-ontology-type">Domain · {termLinks(selected.term.domains)}</div> : null}
                  {selected.term.ranges.length ? <div className="sf-ontology-type">Range · {termLinks(selected.term.ranges)}</div> : null}
                  {selected.term.schema ? <div className="sf-ontology-type">Type · {schemaTypeLabel(selected.term.schema)}</div> : null}
                </section>
              ) : null}
              {selected.kind === 'class' ? (() => {
                const children = entries.filter((entry) => entry.kind === 'class' &&
                  entry.term?.parents.some((parent) => resolveEntry(parent)?.id === selected.id));
                const members = entries.filter((entry) => entry.capability?.operation_class &&
                  (() => {
                    const operationClass = resolveEntry(entry.capability!.operation_class!);
                    return operationClass && classIncludes(operationClass, selected.id);
                  })());
                return <>
                  {children.length ? <section><h3>Subclasses</h3>{termLinks(children.map((entry) => entry.id))}</section> : null}
                  {members.length ? <section><h3>Operations</h3>{termLinks(members.map((entry) => entry.id))}</section> : null}
                </>;
              })() : null}
              {selected.kind === 'field' && selected.column ? (
                <>
                  <div className="sf-ontology-type">
                    type: {columnType(selected.column)}
                    {selected.column.nullable !== undefined
                      ? ` · ${selected.column.nullable ? 'nullable' : 'required'}`
                      : ''}
                  </div>
                  {selected.parentId ? (
                    <div className="sf-ontology-type">
                      <strong>Table</strong>{' '}
                      <OntologyTermLink term={selected.parentId} onOpenTerm={selectTerm}>
                        {resolveEntry(selected.parentId)?.label || selected.parentId}
                      </OntologyTermLink>
                    </div>
                  ) : null}
                  {selected.column.element || selected.column.fields?.length ? (
                    <ul className="sf-ontology-columns">
                      {selected.column.element ? (
                        <OntologyColumn
                          column={selected.column.element}
                          parentId={selected.parentId}
                          onOpenTerm={selectTerm}
                          onOpenColumn={selectColumn}
                        />
                      ) : null}
                      {selected.column.fields?.map((field) => (
                        <OntologyColumn
                          key={field.name}
                          column={field}
                          parentId={selected.parentId}
                          onOpenTerm={selectTerm}
                          onOpenColumn={selectColumn}
                        />
                      ))}
                    </ul>
                  ) : null}
                </>
              ) : null}
              {selected.kind === 'result' && !selected.table ? (
                <div className="sf-ontology-type">type: {selected.type || 'value'}</div>
              ) : null}
              {selected.table ? (
                <section>
                  <h3>Table contract</h3>
                  <div className="sf-ontology-type">type: {selected.type || 'table'}</div>
                  <ul className="sf-ontology-columns">
                    {selected.table.columns.map((column) => (
                      <OntologyColumn
                        key={column.name}
                        column={column}
                        parentId={selected.id}
                        onOpenTerm={selectTerm}
                        onOpenColumn={selectColumn}
                      />
                    ))}
                  </ul>
                </section>
              ) : null}
              {selected.parameter ? (
                <section>
                  <h3>Parameter contract</h3>
                  <div className="sf-ontology-type">type: {schemaTypeLabel(selected.parameter.schema)}</div>
                  {selected.parameter.default !== undefined ? (
                    <div className="sf-ontology-type">default: {JSON.stringify(selected.parameter.default)}</div>
                  ) : null}
                  {selected.usages?.length ? (
                    <div className="sf-ontology-type">
                      <strong>Used by</strong>
                      <ul className="sf-ontology-usage-list">
                        {selected.usages.map((usage) => (
                          <li key={usage}>{usage}</li>
                        ))}
                      </ul>
                    </div>
                  ) : null}
                </section>
              ) : null}
              {selected.capability ? (
                <>
                  <section>
                    <h3>Capability</h3>
                    <div className="sf-ontology-type">Provider · {selected.capability.plugin_label || selected.capability.plugin}
                      {selected.capability.module_label || selected.capability.module_id
                        ? ` · ${selected.capability.module_label || selected.capability.module_id}` : ''}</div>
                    {selected.capability.operation_class ? <div className="sf-ontology-type">Class · {termLinks([selected.capability.operation_class])}</div> : null}
                    {selected.capability.variable_action ? <div className="sf-ontology-type">Variable action · {selected.capability.variable_action}</div> : null}
                    {selected.capability.interface?.guidance ? <p>{selected.capability.interface.guidance}</p> : null}
                  </section>
                  <OntologyCapabilityDetails capability={selected.capability} onOpenTerm={selectTerm} />
                </>
              ) : null}
            </>
          ) : (
            <p>No ontology terms match the search.</p>
          )}
        </article>
      </div>
    </section>
  );
}

function ErrorFallback({ error }: { error: Error }) {
  return (
    <div className="sf-error">
      <strong>streamfind could not render this view.</strong>
      <span>{error.message}</span>
    </div>
  );
}
class ErrorBoundary extends Component<{ children: ReactNode }, { error: Error | null }> {
  state = { error: null as Error | null };
  static getDerivedStateFromError(error: Error) {
    return { error };
  }
  componentDidCatch(error: Error, info: ErrorInfo) {
    console.error('streamfind UI error', error, info);
  }
  render() {
    return this.state.error ? <ErrorFallback error={this.state.error} /> : this.props.children;
  }
}
function BootstrapGate({
  children,
  client,
  onState,
  onSession,
}: {
  children: ReactNode;
  client: streamfindApiClient;
  onState: (state: ServiceState) => void;
  onSession: (session: ServiceSession) => void;
}) {
  const [state, setState] = useState<'loading' | 'exiting' | 'ready' | 'failed'>('loading');
  const [retryKey, setRetryKey] = useState(0);
  useEffect(() => {
    let active = true;
    let timer: number | undefined;
    const minimumReadyAt = Date.now() + 3000;
    const finish = (nextState: 'exiting' | 'failed') => {
      const delay = Math.max(0, minimumReadyAt - Date.now());
      timer = window.setTimeout(() => {
        if (active) setState(nextState);
      }, delay);
    };
    void client
      .connect(onState)
      .then((session) => onSession(session))
      .then(() => finish('exiting'))
      .catch(() => finish('failed'));
    return () => {
      active = false;
      if (timer !== undefined) window.clearTimeout(timer);
      client.disconnect();
    };
  }, [client, onSession, onState, retryKey]);
  useEffect(() => {
    if (state !== 'exiting') return undefined;
    const timer = window.setTimeout(() => setState('ready'), 220);
    return () => window.clearTimeout(timer);
  }, [state]);
  if (state === 'loading' || state === 'exiting')
    return (
      <div data-testid="bootstrap-splash" className={`sf-splash ${state === 'exiting' ? 'sf-splash-exit' : ''}`}>
        <img src={logo} alt="streamfind" />
        <div className="sf-splash-wordmark">streamfind</div>
        <span>Initializing workspace</span>
      </div>
    );
  if (state === 'failed')
    return (
      <div data-testid="bootstrap-splash" className="sf-splash">
        <div className="sf-error">Backend initialization failed.</div>
        <button
          onClick={() => {
            setState('loading');
            setRetryKey((value) => value + 1);
          }}
        >
          Retry
        </button>
      </div>
    );
  return <>{children}</>;
}
function projectFileName(project: ProjectSession): string {
  return (
    project.project_path
      .split(/[\\/]/)
      .pop()
      ?.replace(/\.[^.]+$/, '') || project.session_id
  );
}
function projectParentPath(path: string): string {
  if (/^[A-Za-z]:[\\/]*$/.test(path)) return path.endsWith('\\') || path.endsWith('/') ? path : `${path}\\`;
  if (path === '/') return '/';
  const separator = Math.max(path.lastIndexOf('/'), path.lastIndexOf('\\'));
  if (separator < 0) return '';
  if (/^[A-Za-z]:[\\/]/.test(path) && separator === 2) return path.slice(0, 3);
  return path.slice(0, separator) || path.slice(0, separator + 1);
}
function formatDatabaseSize(bytes: number): string {
  const megabytes = bytes / (1024 * 1024);
  if (megabytes >= 1000) return `${(megabytes / 1024).toFixed(2)} GB`;
  if (megabytes >= 1) return `${megabytes.toFixed(2)} MB`;
  return `${(bytes / 1024).toFixed(1)} KB`;
}
function workflowPlugins(workflow: WorkflowDefinition): string[] {
  const plugins = new Set(
    workflow.operations.map((operation) => {
      return normalizePluginId(operation.operation.split('.')[0]);
    }),
  );
  return [...plugins].sort();
}
function pluginLabel(plugins?: string[]): string {
  const visiblePlugins = (plugins ?? []).filter((plugin) => plugin.toLowerCase() !== 'core');
  if (!visiblePlugins.length) return '';
  if (visiblePlugins.length > 1) return 'Multiple plugins';
  return visiblePlugins[0].replaceAll('-', '_');
}
function projectPluginColor(plugins?: string[]): string {
  return blendPluginColors(plugins);
}
function ProjectCard({
  project,
  summary,
  client,
  onPreview,
  onOpenWorkflow,
  onCopy,
  onClose,
}: {
  project: ProjectSession;
  summary?: WorkflowSummary;
  client: streamfindApiClient | null;
  onPreview: (project: ProjectSession) => void;
  onOpenWorkflow: (project: ProjectSession) => void;
  onCopy: (project: ProjectSession) => void;
  onClose: (project: ProjectSession) => void;
}) {
  const [configuration, setConfiguration] = useState<SchedulerSettingsSnapshot | null>(null);
  const [runPending, setRunPending] = useState(false);
  const [editorOpen, setEditorOpen] = useState(false);
  const [draft, setDraft] = useState<SchedulerSettingsSnapshot | null>(null);
  const [editorLoading, setEditorLoading] = useState(false);
  const [editorSaving, setEditorSaving] = useState(false);
  const [configurationConflict, setConfigurationConflict] = useState(false);
  const projectName = projectFileName(project);

  useEffect(() => {
    let active = true;
    if (!client) return undefined;
    void client.schedulerSettings(project.session_id)
      .then((value) => { if (active) setConfiguration(value); })
      .catch((error: unknown) => {
        if (active) notifyApp({ kind: 'error', message: `Could not load scheduler settings: ${String(error)}` });
      });
    return () => { active = false; };
  }, [client, project.session_id]);

  useEffect(() => {
    if (!editorOpen) return undefined;
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !editorSaving) setEditorOpen(false);
    };
    window.addEventListener('keydown', closeOnEscape);
    return () => window.removeEventListener('keydown', closeOnEscape);
  }, [editorOpen, editorSaving]);

  const openSettings = async () => {
    if (!client) return;
    setEditorOpen(true);
    setEditorLoading(true);
    setConfigurationConflict(false);
    try {
      const value = await client.schedulerSettings(project.session_id);
      setConfiguration(value);
      setDraft(value);
    } catch (error) {
      setEditorOpen(false);
      notifyApp({ kind: 'error', message: `Could not open scheduler settings: ${String(error)}` });
    } finally {
      setEditorLoading(false);
    }
  };

  const saveConfiguration = async (value: SchedulerSettingsSnapshot) => {
    if (!client) return;
    setEditorSaving(true);
    try {
      const saved = await client.set_scheduler_settings(project.session_id, value);
      setConfiguration(saved);
      setDraft(saved);
      setEditorOpen(false);
      setConfigurationConflict(false);
      notifyApp({ kind: 'success', message: `Scheduler settings saved for ${projectName}.` });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      if (/revision.*stale|stale.*revision|conflict/i.test(message)) {
        setConfigurationConflict(true);
        void client.schedulerSettings(project.session_id).then(setConfiguration).catch(() => undefined);
      }
      notifyApp({ kind: 'error', message: `Could not save scheduler settings: ${message}` });
    } finally {
      setEditorSaving(false);
    }
  };

  const workflowIsActive = summary?.state === 'queued' || summary?.state === 'running' || summary?.state === 'cancelling';
  const configuredSchedule = configuration?.scheduler_settings.enabled ? configuration.scheduler_settings : undefined;

  const controlWorkflow = async () => {
    if (!client) return;
    setRunPending(true);
    try {
      if (workflowIsActive) {
        const result = await client.cancelWorkflow(project.session_id);
        notifyApp({ kind: 'info', message: `Workflow cancellation ${result.state} for ${projectName}.` });
      } else {
        const current = configuration ?? await client.schedulerSettings(project.session_id);
        const executionMode = current.scheduler_settings.enabled ? current.scheduler_settings.execution_mode : 'detailed';
        const result = await client.run_workflow(project.session_id, executionMode);
        setConfiguration(current);
        notifyApp({ kind: 'success', message: `Workflow run ${result.state} for ${projectName}.` });
      }
    } catch (error) {
      notifyApp({ kind: 'error', message: `Could not ${workflowIsActive ? 'stop' : 'start'} ${projectName}: ${String(error)}` });
    } finally {
      setRunPending(false);
    }
  };

  const copyDatabasePath = async () => {
    try {
      await navigator.clipboard.writeText(project.project_path);
      notifyApp({ kind: 'success', message: 'Project folder path copied.' });
    } catch {
      notifyApp({ kind: 'error', message: 'Project path could not be copied to the clipboard.' });
    }
  };

  const plugins = summary?.plugins?.length ? summary.plugins : project.plugins ?? [];

  return (
    <article
      className="sf-project-row"
      style={{ '--sf-project-plugin-color': projectPluginColor(plugins) } as CSSProperties}
    >
      <div>
        <strong>{projectFileName(project)}</strong>
        <div className="sf-workflow-summary">
          {summary ? (
            <>
              {summary.operationCount !== undefined && summary.revision !== undefined ? (
                <span>
                  {summary.operationCount} operations · Revision {summary.revision}
                </span>
              ) : null}
              {summary.state === 'running' || summary.state === 'queued' || summary.state === 'cancelling' ? (
                <span className={`sf-workflow-status sf-workflow-status--${summary.state}`}>
                  <i aria-hidden="true" />
                  Workflow {summary.state}
                </span>
              ) : null}
              {summary.state === 'failed' || summary.state === 'interrupted' ? (
                <span className="sf-workflow-status sf-workflow-status--failed">
                  <i aria-hidden="true" />
                  {summary.state === 'interrupted' ? 'Workflow interrupted' : 'Workflow failed'}
                </span>
              ) : null}
              {summary.artifactCount !== undefined ? <span>Results: {summary.artifactCount} published</span> : null}
            </>
          ) : (
            <span>Loading workflow summary…</span>
          )}
        </div>
        <div className="sf-workflow-sizes">
          <span className="sf-workflow-size">DuckDB: {formatDatabaseSize(project.database_size_bytes)}</span>
          <span className="sf-workflow-size">
            Results store: {formatDatabaseSize(project.result_store?.size_bytes || 0)}
          </span>
        </div>
        <span className="sf-project-path">
          <code>{project.project_path}</code>{' '}
          <button
            type="button"
            className="sf-project-path-copy"
            onClick={() => void copyDatabasePath()}
            aria-label={`Copy project folder path for ${projectFileName(project)}`}
            title="Copy project folder path"
          >
            <i className="fa-solid fa-copy" aria-hidden="true" />
          </button>
        </span>
      </div>
      <div className="sf-project-actions">
        <button type="button" onClick={() => void controlWorkflow()} disabled={!client || runPending || (workflowIsActive && summary?.state === 'cancelling')}
          aria-label={`${workflowIsActive ? 'Stop' : 'Run'} workflow for ${projectName}`}
          title={workflowIsActive ? 'Stop workflow' : configuredSchedule ? `Run now using ${configuredSchedule.execution_mode} schedule settings` : 'Run workflow once'}>
          <i className={`fa-solid ${workflowIsActive ? 'fa-stop' : 'fa-play'}`} />
        </button>
        <button type="button" className="sf-project-scheduler-settings" onClick={() => void openSettings()} disabled={!client || editorLoading}
          data-enabled={configuredSchedule ? 'true' : 'false'}
          aria-label={`Scheduler settings for ${projectName}; scheduler ${configuredSchedule ? 'enabled' : 'disabled'}`}
          title={`Scheduler ${configuredSchedule ? 'enabled' : 'disabled'} · Settings`}>
          <i className="fa-solid fa-clock-rotate-left" />
        </button>
        <button
          type="button"
          onClick={() => onPreview(project)}
          aria-label={`Preview ${projectFileName(project)}`}
          title="Preview project"
        >
          <i className="fa-solid fa-eye" />
        </button>
        <button
          type="button"
          onClick={() => onOpenWorkflow(project)}
          aria-label={`Open workflow canvas for ${projectFileName(project)}`}
          title="Open workflow canvas"
        >
          <i className="fa-solid fa-diagram-project" />
        </button>
        <button
          type="button"
          onClick={() => onCopy(project)}
          aria-label={`Copy project ${projectFileName(project)}`}
          title="Copy project"
        >
          <i className="fa-solid fa-clone" />
        </button>

        <button
          type="button"
          onClick={() => onClose(project)}
          aria-label={`Close project ${projectFileName(project)}`}
          title="Disconnect project"
        >
          <i className="fa-solid fa-xmark" />
        </button>
      </div>
      {editorOpen ? createPortal(
        <div className="sf-dialog-backdrop" onMouseDown={(event) => { if (event.target === event.currentTarget && !editorSaving) setEditorOpen(false); }}>
          <section className="sf-dialog sf-scheduler-dialog" role="dialog" aria-modal="true" aria-labelledby={`scheduler-title-${project.session_id}`}>
            <div className="sf-dialog-heading">
              <h2 id={`scheduler-title-${project.session_id}`}>Scheduler settings · {projectName}</h2>
              <button type="button" className="sf-icon-button sf-close-button" onClick={() => setEditorOpen(false)} disabled={editorSaving} aria-label={`Close scheduler settings for ${projectName}`}>
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            {editorLoading || !draft ? <div className="sf-scheduler-body"><p>Loading project configuration…</p></div> : (
              <>
                <div className="sf-scheduler-body">
                  <div className="sf-scheduler-row">
                    <label className="sf-scheduler-check">
                      <input type="checkbox" checked={draft.scheduler_settings.enabled}
                        onChange={(event) => setDraft({ ...draft, scheduler_settings: {
                          ...draft.scheduler_settings,
                          enabled: event.target.checked,
                        } })} />
                      <span><strong>Enable scheduled runs</strong><small>When off, Play runs once. When on, Play starts a run now and repeats using these settings.</small></span>
                    </label>
                  </div>
                  <div className="sf-scheduler-run-fields">
                    <label>Run mode<select value={draft.scheduler_settings.execution_mode} onChange={(event) => setDraft({ ...draft, scheduler_settings: { ...draft.scheduler_settings, execution_mode: event.target.value as 'detailed' | 'pipeline' } })}>
                      <option value="detailed">Detailed</option><option value="pipeline">Pipeline</option>
                    </select></label>
                    <label>Repeat<select value={draft.scheduler_settings.trigger.type} onChange={(event) => setDraft({ ...draft, scheduler_settings: {
                      ...draft.scheduler_settings,
                      trigger: event.target.value === 'interval' ? { type: 'interval', seconds: 300 } : { type: 'after_completion', delay_seconds: 5 },
                    } })}>
                      <option value="interval">At a fixed interval</option><option value="after_completion">After each run finishes</option>
                    </select></label>
                    {draft.scheduler_settings.trigger.type === 'interval' ? (
                      <label>Interval (seconds)<input type="number" min="1" step="1" value={draft.scheduler_settings.trigger.seconds} onChange={(event) => setDraft({ ...draft, scheduler_settings: { ...draft.scheduler_settings, trigger: { type: 'interval', seconds: Number(event.target.value) } } })} /></label>
                    ) : (
                      <label>Delay after completion (seconds)<input type="number" min="0" step="1" value={draft.scheduler_settings.trigger.delay_seconds} onChange={(event) => setDraft({ ...draft, scheduler_settings: { ...draft.scheduler_settings, trigger: { type: 'after_completion', delay_seconds: Number(event.target.value) } } })} /></label>
                    )}
                  </div>
                  <div className="sf-scheduler-row">
                    <label className="sf-scheduler-check">
                      <input type="checkbox" checked={Boolean(draft.scheduler_settings.retry_policy)} onChange={(event) => setDraft({ ...draft, scheduler_settings: {
                        ...draft.scheduler_settings,
                        retry_policy: event.target.checked ? (draft.scheduler_settings.retry_policy ?? { max_retries: 3, retry_delay_seconds: 30 }) : undefined,
                      } })} />
                      <span><strong>Retry failed scheduled runs</strong><small>Leave unchecked to suspend scheduling after a failed run.</small></span>
                    </label>
                  </div>
                  {draft.scheduler_settings.retry_policy ? (
                    <div className="sf-scheduler-retry-fields">
                      <label>Retry attempts<input type="number" min="0" step="1" value={draft.scheduler_settings.retry_policy.max_retries} onChange={(event) => setDraft({ ...draft, scheduler_settings: { ...draft.scheduler_settings, retry_policy: { ...draft.scheduler_settings.retry_policy!, max_retries: Number(event.target.value) } } })} /></label>
                      <label>Delay between attempts (seconds)<input type="number" min="1" step="1" value={draft.scheduler_settings.retry_policy.retry_delay_seconds} onChange={(event) => setDraft({ ...draft, scheduler_settings: { ...draft.scheduler_settings, retry_policy: { ...draft.scheduler_settings.retry_policy!, retry_delay_seconds: Number(event.target.value) } } })} /></label>
                    </div>
                  ) : null}
                  {configurationConflict ? <div className="sf-workflow-failure">Configuration changed elsewhere. Your draft is preserved. Reload the saved settings before resolving the conflict.</div> : null}
                </div>
                <div className="sf-dialog-actions">
                  {configurationConflict ? <button type="button" className="sf-button secondary" onClick={() => void openSettings()}>Reload saved settings</button> : null}
                  <button type="button" className="sf-button secondary" onClick={() => setEditorOpen(false)} disabled={editorSaving}>Cancel</button>
                  <button type="button" className="sf-button primary" onClick={() => void saveConfiguration(draft)} disabled={editorSaving}>{editorSaving ? 'Saving…' : 'Save settings'}</button>
                </div>
              </>
            )}
          </section>
        </div>,
        document.body,
      ) : null}
    </article>
  );
}
const WorkflowOverviewGraph = memo(function WorkflowOverviewGraph({ workflow }: { workflow: WorkflowDefinition }) {
  const nodeWidth = 224;
  const nodeHeight = 126;
  const fallbackGap = 80;
  const fallbackColumns = Math.max(1, Math.ceil(Math.sqrt(workflow.operations.length)));
  const positions = new Map(
    workflow.operations.map((operation, index) => [
      operation.id,
      operation.position && Number.isFinite(operation.position.x) && Number.isFinite(operation.position.y)
        ? operation.position
        : {
            x: (index % fallbackColumns) * (nodeWidth + fallbackGap),
            y: Math.floor(index / fallbackColumns) * (nodeHeight + fallbackGap),
          },
    ]),
  );
  const padding = 80;
  const minX = Math.min(...[...positions.values()].map((position) => position.x), 0) - padding;
  const minY = Math.min(...[...positions.values()].map((position) => position.y), 0) - padding;
  const maxX = Math.max(...[...positions.values()].map((position) => position.x + nodeWidth), nodeWidth) + padding;
  const maxY = Math.max(...[...positions.values()].map((position) => position.y + nodeHeight), nodeHeight) + padding;
  const width = Math.max(520, maxX - minX);
  const height = Math.max(320, maxY - minY);
  const labelLines = (value: string) => {
    const words = value.split(/[._]/).filter(Boolean);
    const lines: string[] = [];
    let current = '';
    for (const word of words) {
      const next = current ? `${current}_${word}` : word;
      if (next.length > 25 && current) {
        lines.push(current);
        current = word;
      } else current = next;
    }
    if (current) lines.push(current);
    return lines.slice(0, 3);
  };
  return (
    <div className="sf-workflow-overview-graph" aria-label="Workflow graph overview">
      {workflow.operations.length === 0 ? (
        <p className="sf-workflow-graph-empty">No workflow operations are defined.</p>
      ) : (
        <svg
          viewBox={`${minX} ${minY} ${width} ${height}`}
          preserveAspectRatio="xMidYMid meet"
          role="img"
          aria-label="Workflow nodes and connections"
        >
          <g className="sf-workflow-graph-edges">
            {workflow.connections.map((connection) => {
              const source = positions.get(connection.source_operation);
              const target = positions.get(connection.target_operation);
              if (!source || !target) return null;
              return (
                <path
                  key={`${connection.source_operation}:${connection.target_operation}:${connection.source_port}:${connection.target_port}`}
                  d={`M ${source.x + nodeWidth} ${source.y + nodeHeight / 2} C ${source.x + nodeWidth + Math.max(70, Math.abs(target.x - source.x) * 0.45)} ${source.y + nodeHeight / 2}, ${target.x - Math.max(70, Math.abs(target.x - source.x) * 0.45)} ${target.y + nodeHeight / 2}, ${target.x} ${target.y + nodeHeight / 2}`}
                />
              );
            })}
          </g>
          <g className="sf-workflow-graph-nodes">
            {workflow.operations.map((operation) => {
              const position = positions.get(operation.id);
              if (!position) return null;
              return (
                <g
                  key={operation.id}
                  className={`sf-workflow-overview-node sf-plugin-${workflowPluginClass(operation.operation)}`}
                  style={
                    { '--sf-overview-node-base': pluginColor(operation.operation.split('.')[0]) } as CSSProperties
                  }
                  transform={`translate(${position.x}, ${position.y})`}
                >
                  <rect width={nodeWidth} height={nodeHeight} rx="8" />
                  <text className="sf-workflow-overview-node-label" x="14" y="29">
                    {labelLines(operation.operation || String(operation.id)).map((line, index) => (
                      <tspan key={`${operation.id}-${line}`} x="14" dy={index === 0 ? 0 : 16}>
                        {line}
                      </tspan>
                    ))}
                  </text>
                </g>
              );
            })}
          </g>
        </svg>
      )}
    </div>
  );
});

function ProjectPreview({
  project,
  client,
  onOpenWorkflow,
  onClose,
}: {
  project: ProjectSession;
  client: streamfindApiClient;
  onOpenWorkflow: (project: ProjectSession) => void;
  onClose: () => void;
}) {
  const [workflow, set_workflow] = useState<WorkflowDefinition | null>(null);
  const [workflowState, setWorkflowState] = useState<WorkflowState | null>(null);
  const [workflowFailure, setWorkflowFailure] = useState<string | null>(null);
  const [artifactCount, setArtifactCount] = useState(0);
  const metadata = workflow?.metadata || {};
  useEffect(() => {
    let active = true;
    client
      .workflowDefinition(project.session_id)
      .then((definition) => {
        if (active) set_workflow(definition.workflow);
      })
      .catch(() => {
        if (active) set_workflow(null);
      });
    client
      .workflowState(project.session_id)
      .then((state) => {
        if (active) setWorkflowState(state.state);
      })
      .catch(() => undefined);
    client
      .workflowEvents(project.session_id)
      .then((history) => {
        if (!active) return;
        const failedEvent = [...history.events]
          .reverse()
          .find((event) => event.type === 'operation.failed' || event.type === 'workflow.failed');
        const payload = failedEvent?.payload;
        const message =
          payload && typeof payload === 'object' && !Array.isArray(payload) && typeof payload.message === 'string'
            ? payload.message
            : null;
        setWorkflowFailure(message);
      })
      .catch(() => undefined);
    const artifactTimer = window.setTimeout(() => {
      void client
        .results(project.session_id)
        .then((artifacts) => {
          if (active) setArtifactCount(artifacts.filter((artifact) => artifact.status === 'published').length);
        })
        .catch(() => undefined);
    }, 250);
    return () => {
      active = false;
      window.clearTimeout(artifactTimer);
    };
  }, [client, project.session_id]);
  const displayState =
    workflowState === 'running' || workflowState === 'queued'
      ? 'running'
      : workflowState === 'cancelling'
        ? 'cancelling'
        : workflowState === 'failed'
          ? 'failed'
          : 'idle';
  const overviewPluginLabel = pluginLabel(workflow ? workflowPlugins(workflow) : project.plugins);
  return (
    <div
      className="sf-dialog-backdrop"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <aside className="sf-dialog sf-project-preview">
        <div className="sf-dialog-heading">
          <div>
            <h2>{projectFileName(project)}</h2>
          </div>
          <button type="button" className="sf-icon-button" onClick={onClose} aria-label="Close project preview">
            <i className="fa-solid fa-xmark" />
          </button>
        </div>
        <div className="sf-project-overview-grid">
          <section className="sf-project-overview-details">
            {overviewPluginLabel ? (
              <span className="sf-project-preview-plugin">{overviewPluginLabel}</span>
            ) : null}
            <code>{project.project_path}</code>
            <div className="sf-workflow-summary">
              <span>
                {workflow?.operations.length ?? 0} operations · Revision {workflow?.metadata.version ?? 0}
              </span>
              <span>State: {displayState}</span>
              <span>Results: {artifactCount} published</span>
              <span>{formatDatabaseSize(project.database_size_bytes)}</span>
              {displayState === 'failed' ? (
                <span
                  className="sf-workflow-failure"
                  title={workflowFailure || 'Open the workflow canvas to inspect the terminal history.'}
                >
                  Failure: {workflowFailure || 'Open the workflow canvas to inspect the terminal history.'}
                </span>
              ) : null}
            </div>
            <h3>Workflow metadata</h3>
            <pre className="sf-workflow-metadata-json">{JSON.stringify(metadata, null, 2)}</pre>
          </section>
          <section className="sf-project-overview-graph">
            {workflow ? <WorkflowOverviewGraph workflow={workflow} /> : <p>Loading workflow overview…</p>}
          </section>
        </div>
        <div className="sf-dialog-actions">
          <button type="button" className="sf-button secondary" onClick={onClose}>
            Close
          </button>
          <button type="button" className="sf-button" onClick={() => onOpenWorkflow(project)}>
            Open workflow
          </button>
        </div>
      </aside>
    </div>
  );
}

function WorkflowDemoPreview({
  demo,
  onCreate,
  onClose,
}: {
  demo: WorkflowDemoMetadata;
  onCreate: () => void;
  onClose: () => void;
}) {
  const metadata = demo.workflow.metadata || {};
  const description = demo.description || String(metadata.description || 'Workflow demonstration');
  return (
    <div
      className="sf-dialog-backdrop"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <aside className="sf-dialog sf-project-preview sf-workflow-demo-preview">
        <div className="sf-dialog-heading">
          <div>
            <h2>{demo.name}</h2>
            <p>{description}</p>
          </div>
          <button type="button" className="sf-icon-button" onClick={onClose} aria-label="Close workflow demo preview">
            <i className="fa-solid fa-xmark" />
          </button>
        </div>
        <div className="sf-project-overview-grid">
          <section className="sf-project-overview-details">
            <div className="sf-workflow-summary">
              <span>{demo.workflow.operations.length} operations</span>
            </div>
            <h3>Workflow metadata</h3>
            <pre className="sf-workflow-metadata-json">{JSON.stringify(metadata, null, 2)}</pre>
          </section>
          <section className="sf-project-overview-graph">
            <WorkflowOverviewGraph workflow={demo.workflow} />
          </section>
        </div>
        <div className="sf-dialog-actions">
          <button type="button" className="sf-button secondary" onClick={onClose}>
            Close
          </button>
          <button type="button" className="sf-button" onClick={onCreate}>
            Create Workflow
          </button>
        </div>
      </aside>
    </div>
  );
}
function ProjectWorkspace({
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
    <div className="sf-page sf-project-workspace">
      <WorkflowCanvas
        project={project}
        capabilities={capabilities}
        client={client}
        onProjectHub={onProjectHub}
        onOpenOntologyWiki={onOpenOntologyWiki}
      />
    </div>
  );
}
function ProjectHub({
  serviceState,
  projects,
  client,
  onOpened,
  onAdded,
  onProjectsRefreshed,
  onPreview,
  onOpenWorkflow,
  onCloseProject,
}: {
  serviceState: ServiceState;
  projects: ProjectSession[];
  client: streamfindApiClient | null;
  onOpened: (project: ProjectSession) => void;
  onAdded: (project: ProjectSession) => void;
  onProjectsRefreshed: (projects: ProjectSession[]) => void;
  onPreview: (project: ProjectSession) => void;
  onOpenWorkflow: (project: ProjectSession) => void;
  onCloseProject: (project: ProjectSession) => void;
}) {
  const [mode, setMode] = useState<'create' | 'open' | null>(null);
  const [parentPath, setParentPath] = useState('');
  const [projectName, setProjectName] = useState('');
  const [projectPath, setProjectPath] = useState('');
  const [copySource, setCopySource] = useState<ProjectSession | null>(null);
  const [copyParentPath, setCopyParentPath] = useState('');
  const [copyProjectName, setCopyProjectName] = useState('');
  const [copying, setCopying] = useState(false);
  const [folderPickerMode, setFolderPickerMode] = useState<'parent' | 'project' | null>(null);
  const [submitting, setSubmitting] = useState(false);
  const [summaries, setSummaries] = useState<Record<string, WorkflowSummary>>({});
  const [demos, setDemos] = useState<WorkflowDemoMetadata[]>([]);
  const [demosOpen, setDemosOpen] = useState(false);
  const [selectedDemo, setSelectedDemo] = useState<WorkflowDemoMetadata | null>(null);
  const [workflowMetadataText, setWorkflowMetadataText] = useState(defaultWorkflowMetadataText);

  useEffect(() => {
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== 'Escape') return;
      if (demosOpen) setDemosOpen(false);
      else if (mode) setMode(null);
      else if (copySource && !copying) setCopySource(null);
      else if (selectedDemo) setSelectedDemo(null);
      else setMode(null);
    };
    window.addEventListener('keydown', closeOnEscape);
    return () => window.removeEventListener('keydown', closeOnEscape);
  }, [copySource, copying, demosOpen, mode, selectedDemo]);

  useEffect(() => {
    let active = true;
    if (!client) return undefined;
    void client
      .projects()
      .then((items) => {
        if (active) onProjectsRefreshed(items);
      })
      .catch(() => undefined);
    return () => {
      active = false;
    };
  }, [client, onProjectsRefreshed]);

  useEffect(() => {
    let active = true;
    if (!client || !demosOpen) return undefined;
    client
      .workflowDemos()
      .then((items) => {
        if (active) setDemos(items);
      })
      .catch(() => {
        if (active) setDemos([]);
      });
    return () => {
      active = false;
    };
  }, [client, demosOpen]);

  useEffect(() => {
    let active = true;
    if (!client) return undefined;

    const loadSummaries = async () => {
      const entries = await Promise.all(
        projects.map(async (project) => {
          const [workflow_result, stateResult] = await Promise.allSettled([
            typeof client.workflowDefinition === 'function'
              ? client.workflowDefinition(project.session_id)
              : Promise.reject(new Error('workflow definition unavailable')),
            client.workflowState(project.session_id),
          ]);
          if (stateResult.status !== 'fulfilled') return null;
          const workflow = workflow_result.status === 'fulfilled' ? workflow_result.value.workflow : undefined;
          return [
            project.session_id,
            {
              ...(workflow
                ? {
                    operationCount: workflow.operations.length,
                    revision: workflow.metadata.version,
                    plugins: workflowPlugins(workflow),
                  }
                : {}),
              state: stateResult.value.state,
            },
          ] as const;
        }),
      );
      if (active)
        setSummaries(
          Object.fromEntries(entries.filter((entry): entry is readonly [string, WorkflowSummary] => entry !== null)),
        );
    };
    void loadSummaries();

    const stateTimer = window.setInterval(() => {
      void Promise.all(
        projects.map(async (project) => {
          try {
            const state = await client.workflowState(project.session_id);
            let workflow: Awaited<ReturnType<NonNullable<typeof client.workflowDefinition>>>['workflow'] | undefined;
            if (
              ['completed', 'failed', 'cancelled'].includes(state.state) &&
              typeof client.workflowDefinition === 'function'
            ) {
              try {
                workflow = (await client.workflowDefinition(project.session_id)).workflow;
              } catch {
                workflow = undefined;
              }
            }
            return [project.session_id, state.state, workflow] as const;
          } catch {
            return null;
          }
        }),
      ).then((entries) => {
        if (!active) return;
        setSummaries((current) => {
          const next = { ...current };
          for (const entry of entries) {
            if (!entry || !next[entry[0]]) continue;
            next[entry[0]] = {
              ...next[entry[0]],
              ...(entry[2]
                ? {
                    operationCount: entry[2].operations.length,
                    revision: entry[2].metadata.version,
                    plugins: workflowPlugins(entry[2]),
                  }
                : {}),
              state: entry[1],
            };
          }
          return next;
        });
      });
    }, 1000);

    const artifactTimer = window.setTimeout(() => {
      void Promise.all(
        projects.map(async (project) => {
          try {
            const artifacts = await client.results(project.session_id);
            return [
              project.session_id,
              artifacts.filter((artifact) => artifact.status === 'published').length,
            ] as const;
          } catch {
            return null;
          }
        }),
      ).then((entries) => {
        if (!active) return;
        setSummaries((current) => {
          const next = { ...current };
          for (const entry of entries) if (entry) next[entry[0]] = { ...next[entry[0]], artifactCount: entry[1] };
          return next;
        });
      });
    }, 1500);
    return () => {
      active = false;
      window.clearInterval(stateTimer);
      window.clearTimeout(artifactTimer);
    };
  }, [client, projects]);
  const submit = async (event: FormEvent) => {
    event.preventDefault();
    if (!client || !mode) return;
    setSubmitting(true);
    try {
      const selectedPath = mode === 'create' ? projectContainerPath(parentPath, projectName) : projectPath.trim();
      const selectedName = projectNameFromPath(selectedPath);
      const sessionId = mode === 'create' ? uniqueSessionId(selectedName, projects) : selectedName;
      const workflowMetadata =
        mode === 'create' ? requireWorkflowMetadata(JSON.parse(workflowMetadataText)) : undefined;
      const project = await client.createProject({
        session_id: sessionId,
        project_path: selectedPath,
        mode,
        workflow_metadata: workflowMetadata,
      });
      if (mode === 'open') notifyProjectDiagnostics(project);
      if (selectedDemo && mode === 'create') {
        const initialDefinition = await client.workflowDefinition(project.session_id);
        const workflow = {
          ...selectedDemo.workflow,
          definition_revision: initialDefinition.workflow.metadata.definition_revision,
          metadata: workflowMetadata as WorkflowDefinition['metadata'],
        };
        const validation = await client.validate_workflow(project.session_id, workflow);
        if (!validation.valid)
          throw new Error(validation.diagnostics.map((item) => item.message).join('; ') || 'Workflow demo is invalid.');
        await client.saveWorkflow(project.session_id, workflow);
      }
      (mode === 'open' ? onAdded : onOpened)(project);
      notifyApp({
        kind: 'success',
        message: `${selectedDemo ? 'Saved' : mode === 'create' ? 'Created' : 'Opened'} project ${selectedName}${selectedDemo ? ` with ${selectedDemo.name}` : ''}.`,
      });
      setSelectedDemo(null);
      setMode(null);
    } catch (error) {
      notifyApp({ kind: 'error', message: error instanceof Error ? error.message : 'Project request failed.' });
    } finally {
      setSubmitting(false);
    }
  };
  const beginCopy = (source: ProjectSession) => {
    setCopySource(source);
    setCopyParentPath(projectParentPath(source.project_path));
    setCopyProjectName(`${projectFileName(source)}-copy`);
  };
  const submitCopy = async (event: FormEvent) => {
    event.preventDefault();
    if (!client || !copySource) return;
    setCopying(true);
    const destinationPath = projectContainerPath(copyParentPath, copyProjectName);
    let copied = false;
    try {
      await client.copyProject(copySource.session_id, destinationPath);
      copied = true;
      const name = projectNameFromPath(destinationPath);
      const opened = await client.createProject({
        session_id: uniqueSessionId(name, projects),
        project_path: destinationPath,
        mode: 'open',
      });
      onAdded(opened);
      setCopySource(null);
      notifyApp({ kind: 'success', message: `Copied and opened project ${name}.` });
    } catch (error) {
      const detail = error instanceof Error ? error.message : 'Project copy failed.';
      if (copied) {
        setCopySource(null);
        notifyApp({ kind: 'error', message: `Project was copied to ${destinationPath}, but could not be opened: ${detail}` });
      } else {
        notifyApp({ kind: 'error', message: detail });
      }
    } finally {
      setCopying(false);
    }
  };
  const chooseFolder = (targetMode: 'parent' | 'project') => {
    if (!client) return;
    setFolderPickerMode(targetMode);
  };
  const canInteract = serviceState === 'ready' && client !== null;
  let projectPathPreview = 'Choose a parent folder and project name';
  if (parentPath && projectName) {
    try { projectPathPreview = projectContainerPath(parentPath, projectName); }
    catch { projectPathPreview = 'Enter a valid folder name'; }
  }
  return (
    <div className="sf-page sf-project-hub">
      <div className="sf-card-grid">
        <button
          className="sf-card action-card"
          style={{ '--sf-project-plugin-color': projectPluginColor(['core']) } as CSSProperties}
          disabled={!canInteract}
          onClick={() => {
            setParentPath('');
            setProjectName('');
            setSelectedDemo(null);
            setWorkflowMetadataText(defaultWorkflowMetadataText);
            setMode('create');
          }}
        >
          <span className="sf-card-icon">
            <i className="fa-solid fa-folder-plus" />
          </span>
          <strong>Create workflow</strong>
        </button>
        <button
          className="sf-card action-card"
          style={{ '--sf-project-plugin-color': projectPluginColor(['core']) } as CSSProperties}
          disabled={!canInteract}
          onClick={() => {
            setProjectPath('');
            setMode('open');
          }}
        >
          <span className="sf-card-icon">
            <i className="fa-solid fa-folder-open" />
          </span>
          <strong>Open workflow</strong>
        </button>
        <button
          className="sf-card action-card"
          style={{ '--sf-project-plugin-color': projectPluginColor(['core']) } as CSSProperties}
          disabled={!canInteract}
          onClick={() => setDemosOpen(true)}
        >
          <span className="sf-card-icon">
            <i className="fa-solid fa-list-check" />
          </span>
          <strong>Workflow demos</strong>
        </button>
        {projects.map((project) => (
          <ProjectCard
            key={project.session_id}
            project={project}
            summary={summaries[project.session_id]}
            client={client}
            onPreview={onPreview}
            onOpenWorkflow={onOpenWorkflow}
            onCopy={beginCopy}
            onClose={onCloseProject}
          />
        ))}
      </div>
      {demosOpen ? (
        <div
          className="sf-dialog-backdrop"
          onMouseDown={(event) => {
            if (event.target === event.currentTarget) setDemosOpen(false);
          }}
        >
          <div className="sf-dialog sf-workflow-demo-dialog">
            <div className="sf-dialog-heading sf-dialog-heading-actions-only">
              <button
                type="button"
                className="sf-icon-button sf-close-button"
                onClick={() => setDemosOpen(false)}
                aria-label="Close workflow demos"
              >
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            <div className="sf-demo-list">
              {demos.length === 0 ? (
                <p>No valid workflow demos are registered in the installed plugins.</p>
              ) : (
                demos.map((demo) => (
                  <button
                    key={demo.id}
                    type="button"
                    className="sf-demo-list-item"
                    style={
                      {
                        '--sf-project-plugin-color': projectPluginColor(workflowPlugins(demo.workflow)),
                      } as CSSProperties
                    }
                    onClick={() => {
                      const metadata = demo.workflow.metadata ?? {};
                      setSelectedDemo(demo);
                      setWorkflowMetadataText(JSON.stringify(metadata, null, 2));
                      setParentPath('');
                      setProjectName('');
                      setDemosOpen(false);
                    }}
                  >
                    <span className="sf-card-icon">
                      <i className="fa-solid fa-diagram-project" />
                    </span>
                    <span>
                      <strong>{demo.name || String(demo.workflow.metadata?.name || demo.id)}</strong>
                      <small>
                        {demo.description || String(demo.workflow.metadata?.description || 'Workflow demonstration')}
                      </small>
                    </span>
                  </button>
                ))
              )}
            </div>
          </div>
        </div>
      ) : null}
      {selectedDemo && !mode ? (
        <WorkflowDemoPreview
          demo={selectedDemo}
          onClose={() => setSelectedDemo(null)}
          onCreate={() => setMode('create')}
        />
      ) : null}
      {mode ? (
        <div
          className="sf-dialog-backdrop"
          onMouseDown={(event) => {
            if (event.target === event.currentTarget && !submitting) setMode(null);
          }}
        >
          <form
            className={`sf-dialog ${mode === 'create' ? 'sf-create-workflow-dialog' : ''} ${mode === 'open' ? 'sf-open-project-dialog' : ''}`}
            onSubmit={submit}
          >
            <div className="sf-dialog-heading">
              <div>
                <h2>
                  {mode === 'create' ? (selectedDemo ? 'Create workflow from demo' : 'Create project') : 'Open project'}
                </h2>
              </div>
              <button
                type="button"
                className="sf-icon-button sf-close-button"
                onClick={() => setMode(null)}
                disabled={submitting}
                aria-label="Close project dialog"
              >
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            {mode === 'create' ? (
              <>
                <label>
                  Parent folder
                  <div className="sf-input-with-button">
                    <input value={parentPath} onChange={(event) => setParentPath(event.target.value)} placeholder="C:/projects" required />
                    <button type="button" className="sf-button secondary" onClick={() => void chooseFolder('parent')} disabled={submitting}>Browse</button>
                  </div>
                </label>
                <label>
                  Project name
                  <input value={projectName} onChange={(event) => setProjectName(event.target.value)} placeholder="river-screening" required />
                </label>
                <div className="sf-project-path-preview">
                  Project folder: <code>{projectPathPreview}</code>
                </div>
              </>
            ) : (
              <label>
                Project folder (.sf)
                <div className="sf-input-with-button">
                  <input value={projectPath} onChange={(event) => setProjectPath(event.target.value)} placeholder="C:/projects/river-screening.sf" required />
                  <button type="button" className="sf-button secondary" onClick={() => void chooseFolder('project')} disabled={submitting}>Browse</button>
                </div>
              </label>
            )}

            {mode === 'create' ? (
              <label>
                Workflow metadata JSON
                <textarea
                  value={workflowMetadataText}
                  onChange={(event) => setWorkflowMetadataText(event.target.value)}
                  rows={8}
                  spellCheck={false}
                  aria-label="Workflow metadata JSON"
                  required
                />
                <small>Add or edit any JSON metadata entries before creation.</small>
              </label>
            ) : null}

            <div className="sf-dialog-actions">
              <button type="button" className="sf-button secondary" onClick={() => setMode(null)} disabled={submitting}>
                Cancel
              </button>
              <button type="submit" className="sf-button" disabled={submitting || (mode === 'create' && (!parentPath || !projectName))}>
                {submitting
                  ? 'Working…'
                  : mode === 'create'
                    ? selectedDemo
                      ? 'Create Workflow'
                      : 'Create project'
                    : 'Open project'}
              </button>
            </div>
          </form>
        </div>
      ) : null}
      {copySource ? (
        <div
          className="sf-dialog-backdrop"
          onMouseDown={(event) => {
            if (event.target === event.currentTarget && !copying) setCopySource(null);
          }}
        >
          <form className="sf-dialog sf-copy-project-dialog" onSubmit={submitCopy}>
            <div className="sf-dialog-heading">
              <div><h2>Copy project</h2></div>
              <button
                type="button"
                className="sf-icon-button sf-close-button"
                onClick={() => setCopySource(null)}
                disabled={copying}
                aria-label="Close copy project dialog"
              >
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            <p>Copying {projectFileName(copySource)} keeps its workflow and workflow metadata, starts with scheduling disabled, and uses an empty results store.</p>
            <label>
              Parent folder
              <div className="sf-input-with-button">
                <input
                  aria-label="Copy destination parent folder"
                  value={copyParentPath}
                  onChange={(event) => setCopyParentPath(event.target.value)}
                  required
                />
                <button type="button" className="sf-button secondary" onClick={() => void chooseFolder('parent')} disabled={copying}>Browse</button>
              </div>
            </label>
            <label>
              Project name
              <input
                aria-label="Copy destination project name"
                value={copyProjectName}
                onChange={(event) => setCopyProjectName(event.target.value)}
                required
              />
            </label>
            <div className="sf-project-path-preview">
              Project folder: <code>{copyParentPath && copyProjectName
                ? projectContainerPath(copyParentPath, copyProjectName)
                : 'Choose a parent folder and project name'}</code>
            </div>
            <div className="sf-dialog-actions">
              <button type="button" className="sf-button secondary" onClick={() => setCopySource(null)} disabled={copying}>Cancel</button>
              <button type="submit" className="sf-button" disabled={copying || !copyParentPath || !copyProjectName}>
                {copying ? 'Copying…' : 'Copy project'}
              </button>
            </div>
          </form>
        </div>
      ) : null}
      {folderPickerMode && client ? (
        <ProjectFolderPicker
          client={client}
          mode={folderPickerMode}
          initialPath={folderPickerMode === 'project'
            ? projectParentPath(projectPath)
            : projectParentPath(copySource ? copyParentPath : parentPath)}
          selectedPath={folderPickerMode === 'project'
            ? projectPath
            : copySource ? copyParentPath : parentPath}
          onClose={() => setFolderPickerMode(null)}
          onSelect={(path) => {
            if (folderPickerMode === 'parent' && copySource) setCopyParentPath(path);
            else if (folderPickerMode === 'parent') setParentPath(path);
            else setProjectPath(path);
            setFolderPickerMode(null);
          }}
        />
      ) : null}
    </div>
  );
}
function SettingsPane({
  mode,
  palette,
  style,
  onMode,
  onPalette,
  onStyle,
  onClose,
}: {
  mode: ThemeMode;
  palette: Palette;
  style: Style;
  onMode: (value: ThemeMode) => void;
  onPalette: (value: Palette) => void;
  onStyle: (value: Style) => void;
  onClose: () => void;
}) {
  return (
    <div
      className="sf-side-pane-backdrop sf-settings-backdrop"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <aside className="sf-side-pane sf-settings-pane" aria-label="Color and style settings">
        <div className="sf-settings-heading">
          <h2>Settings</h2>
          <button className="sf-icon-button sf-close-button" onClick={onClose} aria-label="Close settings">
            <i className="fa-solid fa-xmark" />
          </button>
        </div>
        <section className="sf-settings-section">
          <span className="sf-settings-label">Appearance</span>
          <div className="sf-option-grid">
            {(['light', 'dark'] as ThemeMode[]).map((value) => (
              <button
                key={value}
                className={`sf-option ${mode === value ? 'selected' : ''}`}
                onClick={() => onMode(value)}
              >
                <strong>{value === 'light' ? 'Light' : 'Dark'}</strong>
                <span>{value === 'light' ? 'Bright surface scale' : 'Low-luminance workbench'}</span>
              </button>
            ))}
          </div>
        </section>
        <section className="sf-settings-section">
          <span className="sf-settings-label">Palettes</span>
          <div className="sf-option-grid">
            {palettes.map((item) => (
              <button
                key={item.id}
                className={`sf-option ${palette === item.id ? 'selected' : ''}`}
                onClick={() => onPalette(item.id)}
              >
                <strong>{item.label}</strong>
                <span>{item.description}</span>
                <span className="sf-swatches">
                  {item.swatches.map((swatch) => (
                    <i key={swatch} style={{ background: swatch }} />
                  ))}
                </span>
              </button>
            ))}
          </div>
        </section>
        <section className="sf-settings-section">
          <span className="sf-settings-label">Layout style</span>
          <div className="sf-option-grid">
            {styles.map((item) => (
              <button
                key={item.id}
                className={`sf-option ${style === item.id ? 'selected' : ''}`}
                onClick={() => onStyle(item.id)}
              >
                <strong>{item.label}</strong>
                <span>{item.description}</span>
              </button>
            ))}
          </div>
        </section>
      </aside>
    </div>
  );
}
function BackendStatusPane({
  state,
  onClose,
  endpoint,
  serviceSession,
}: {
  state: ServiceState;
  onClose: () => void;
  endpoint: string;
  serviceSession: ServiceSession | null;
}) {
  const serviceInstance = serviceSession?.service_instance;
  const startedAt = serviceInstance?.started_at;
  const startedAtLabel = startedAt ? new Date(startedAt).toLocaleString() : 'unavailable';
  const detail = (label: string, value: string | number | null | undefined, title?: string) => (
    <div key={label}>
      <dt>{label}</dt>
      <dd title={title ?? (typeof value === 'string' ? value : undefined)}>
        {value === null || value === undefined || value === '' ? 'unavailable' : value}
      </dd>
    </div>
  );

  return (
    <div
      className="sf-side-pane-backdrop sf-backend-backdrop"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <aside className="sf-side-pane sf-backend-pane" aria-label="streamfind service health">
        <div className="sf-backend-heading">
          <div>
            <h2>System health</h2>
          </div>
          <button className="sf-icon-button sf-close-button" onClick={onClose} aria-label="Close backend details">
            <i className="fa-solid fa-xmark" />
          </button>
        </div>
        <section className="sf-backend-section" aria-labelledby="sf-backend-service-heading">
          <div className="sf-backend-section-heading">
            <div>
              <h3 id="sf-backend-service-heading">streamfind service</h3>
            </div>
            <span className={`sf-health-check ${state}`}>{state === 'ready' ? 'connected' : state}</span>
          </div>
          <dl>
            {detail('Endpoint', endpoint.replace(/^https?:\/\//, ''))}
            {detail('Instance ID', serviceInstance?.service_instance_id)}
            {detail('Service process ID', serviceInstance?.process_id)}
            {detail('Service executable', serviceInstance?.executable)}
            {detail('Tray manager process ID', serviceInstance?.manager_process_id)}
            {detail('Tray manager executable', serviceInstance?.manager_executable)}
            {detail('Started', startedAtLabel, startedAt)}
            {detail('API protocol', serviceInstance?.protocol_version)}
            {detail('Open projects', serviceSession?.projects?.length ?? 0)}
          </dl>
        </section>
      </aside>
    </div>
  );
}
function AppShell({
  client,
  serviceState,
  serviceSession,
}: {
  client: streamfindApiClient;
  serviceState: ServiceState;
  serviceSession: ServiceSession | null;
}) {
  const [theme, setTheme] = useState<ThemeMode>(initialTheme);
  const [palette, setPalette] = useState<Palette>(
    () => (localStorage.getItem('streamfind.palette') as Palette) || 'streamfind',
  );
  const [style, setStyle] = useState<Style>(() => (localStorage.getItem('streamfind.style') as Style) || 'classic');
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [backendOpen, setBackendOpen] = useState(false);
  const [ontologyWikiTerm, setOntologyWikiTerm] = useState<string | null>(null);
  const [projectPathCopied, setProjectPathCopied] = useState(false);

  useEffect(() => installOverlayStack(), []);

  useEffect(() => {
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== 'Escape') return;
      if (ontologyWikiTerm !== null) {
        event.preventDefault();
        event.stopImmediatePropagation();
        setOntologyWikiTerm(null);
        return;
      }
      setSettingsOpen(false);
      setBackendOpen(false);
    };
    window.addEventListener('keydown', closeOnEscape);
    return () => window.removeEventListener('keydown', closeOnEscape);
  }, [ontologyWikiTerm]);
  const [projects, setProjects] = useState<ProjectSession[]>([]);
  const [capabilities, setCapabilities] = useState<ServiceCapabilities>({
    protocol_version: '1.0',
    operations: [],
    ontology_terms: [],
    endpoints: [],
  });
  const [capabilityState, setCapabilityState] = useState<'loading' | 'ready' | 'error'>('loading');
  const capabilitiesLoaded = useRef(false);
  const [capabilityAttempt, setCapabilityAttempt] = useState(0);
  const [activeProject, setActiveProject] = useState<ProjectSession | null>(null);
  const [previewProject, setPreviewProject] = useState<ProjectSession | null>(null);
  const projectOpen = activeProject !== null;
  useEffect(() => {
    let active = true;
    const refreshProjects = (updateActiveProject = true) =>
      client
        .projects()
        .then((items) => {
          if (active) {
            setProjects(items);
            if (!updateActiveProject) return;
            const sessionId = routeFromHash().sessionId;
            if (sessionId) {
              const project = items.find((item) => item.session_id === sessionId);
              if (project) {
                setActiveProject(project);
              } else {
                navigateHash('projects');
              }
            }
          }
        })
        .catch(() => undefined);
    const unsubscribe = client.subscribe((event) => {
      const refreshAfterExecution =
        event.type === 'operation.completed' ||
        event.type === 'workflow.completed' ||
        event.type === 'workflow.failed' ||
        event.type === 'workflow.cancelled';
      if (
        event.type !== 'project.created' &&
        event.type !== 'project.opened' &&
        event.type !== 'project.closed' &&
        event.type !== 'project.updated' &&
        !refreshAfterExecution
      )
        return;

      if (refreshAfterExecution) {
        // Execution changes result inventory and store size without changing
        // the project list. Refresh descriptors so the hub card is current,
        // while leaving the active canvas session untouched.
        void refreshProjects(false);
        return;
      }

      // Project lifecycle events carry the session DTO. Apply it immediately so
      // the workspace responds to MCP or CLI changes without waiting for a
      // second request (which may be delayed or briefly fail while a project is
      // being attached). The list request below remains the authoritative
      // reconciliation step.
      const changed = event.project;
      if (changed && typeof changed === 'object' && !Array.isArray(changed)) {
        const candidate = changed as Partial<ProjectSession>;
        if (typeof candidate.session_id === 'string' && typeof candidate.project_path === 'string') {
          if (event.type === 'project.opened') notifyProjectDiagnostics(candidate);
          if (event.type === 'project.closed') {
            setProjects((items) => items.filter((item) => item.session_id !== candidate.session_id));
            if (routeFromHash().sessionId === candidate.session_id) {
              setActiveProject(null);
              navigateHash('projects');
            }
          } else if (typeof candidate.database_size_bytes === 'number' && Array.isArray(candidate.plugins)) {
            const project = candidate as ProjectSession;
            setProjects((items) => [project, ...items.filter((item) => item.session_id !== project.session_id)]);
            setActiveProject((current) => (current?.session_id === project.session_id ? project : current));
          }
        }
      }
      void refreshProjects();
    });
    refreshProjects();
    return () => {
      active = false;
      unsubscribe();
    };
  }, [client]);

  useEffect(() => {
    if (serviceState !== 'ready') return undefined;
    let active = true;
    client.capabilities().then((value) => {
      if (!active) return;
      setCapabilities(value);
      capabilitiesLoaded.current = true;
      setCapabilityState('ready');
    }).catch(() => {
      if (active && !capabilitiesLoaded.current) setCapabilityState('error');
    });
    return () => { active = false; };
  }, [client, capabilityAttempt, serviceState]);

  useEffect(() => {
    document.documentElement.dataset.theme = theme;
    localStorage.setItem('streamfind.theme', theme);
  }, [theme]);
  useEffect(() => {
    document.documentElement.dataset.palette = palette;
    localStorage.setItem('streamfind.palette', palette);
  }, [palette]);
  useEffect(() => {
    document.documentElement.dataset.style = style;
    localStorage.setItem('streamfind.style', style);
  }, [style]);
  useEffect(() => {
    const onHashChange = () => {
      const next = routeFromHash();
      setActiveProject((current) => next.sessionId
        ? projects.find((item) => item.session_id === next.sessionId) ??
          (current?.session_id === next.sessionId ? current : null)
        : null);
    };
    window.addEventListener('hashchange', onHashChange);
    return () => window.removeEventListener('hashchange', onHashChange);
  }, [projects]);
  useEffect(() => {
    if (!settingsOpen && !backendOpen && !previewProject) return undefined;
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key !== 'Escape') return;
      if (backendOpen) setBackendOpen(false);
      else if (settingsOpen) setSettingsOpen(false);
      else setPreviewProject(null);
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [backendOpen, previewProject, settingsOpen]);
  const openProject = (project: ProjectSession) => {
    setPreviewProject(null);
    setActiveProject(project);
    navigateHash('workflow', project.session_id);
  };

  const closeProject = () => {
    setActiveProject(null);
    navigateHash('projects');
  };
  const copyProjectPath = async () => {
    if (!activeProject?.project_path) return;
    try {
      await navigator.clipboard.writeText(activeProject.project_path);
      setProjectPathCopied(true);
      window.setTimeout(() => setProjectPathCopied(false), 1600);
    } catch {
      notifyApp({ kind: 'error', message: 'Project path could not be copied to the clipboard.' });
    }
  };
  const disconnectProject = async (project: ProjectSession) => {
    try {
      await client.closeProject(project.session_id);
      setProjects((items) => items.filter((item) => item.session_id !== project.session_id));
      if (activeProject?.session_id === project.session_id) closeProject();
      notifyApp({ kind: 'info', message: `Disconnected project ${projectFileName(project)}.` });
    } catch (error) {
      notifyApp({ kind: 'error', message: error instanceof Error ? error.message : 'Project disconnect failed.' });
    }
  };

  return (
    <div className="sf-shell">
      <main className={`sf-main${activeProject ? ' sf-main-workspace' : ''}`}>
        <header className="sf-topbar">
          <div className="sf-context">
            <img className="sf-topbar-logo" src={logo} alt="" />
            <div className={`sf-topbar-brand ${activeProject ? 'is-project' : ''}`}>
              {activeProject ? (
                <>
                  <strong>{projectFileName(activeProject)}</strong>
                  <button
                    type="button"
                    className="sf-context-copy"
                    onClick={() => void copyProjectPath()}
                    aria-label="Copy project folder path"
                    title={projectPathCopied ? 'Project folder path copied' : 'Copy project folder path'}
                  >
                    <i className={`fa-solid ${projectPathCopied ? 'fa-check' : 'fa-copy'}`} />
                  </button>
                </>
              ) : (
                <>
                  <strong>streamfind</strong>
                  <span>WORKSPACE</span>
                </>
              )}
            </div>
          </div>
          <div className="sf-topbar-actions">
            <button
              className="sf-icon-button sf-ontology-wiki-button"
              onClick={() => setOntologyWikiTerm('')}
              aria-label="Open ontology wiki"
              title="Open ontology wiki"
            >
              <i className="fa-solid fa-book-open" />
            </button>
            <button
              className="sf-backend-button"
              onClick={() => setBackendOpen(true)}
              aria-label={`System health: ${serviceState}`}
              title="System health: streamfind service"
            >
              <span className={`sf-connection-dot ${serviceState}`} />
              <i className="fa-solid fa-heart-pulse" />
            </button>
            <button
              className="sf-icon-button sf-settings-icon"
              onClick={() => setSettingsOpen(true)}
              aria-label="Open appearance settings"
            >
              <i className="fa-solid fa-gear" />
            </button>
          </div>
        </header>
        <div className="sf-content">
          <ErrorBoundary>
            {activeProject && capabilityState !== 'ready' ? (
              <div className="sf-page" role="status">
                {capabilityState === 'error' ? (
                  <>
                    <p>Operation definitions could not be loaded. The workflow has not been opened.</p>
                    <button type="button" className="sf-button" onClick={() => {
                      setCapabilityState('loading');
                      setCapabilityAttempt((attempt) => attempt + 1);
                    }}>Retry loading operations</button>
                    <button type="button" className="sf-button" onClick={closeProject}>Project Hub</button>
                  </>
                ) : <p>Loading operation definitions…</p>}
              </div>
            ) : activeProject ? (
              <ProjectWorkspace
                project={activeProject}
                capabilities={capabilities}
                client={client}
                onProjectHub={closeProject}
                onOpenOntologyWiki={(term) => setOntologyWikiTerm(term || '')}
              />
            ) : (
              <ProjectHub
                serviceState={serviceState}
                projects={projects}
                client={client}
                onOpened={openProject}
                onAdded={(project) =>
                  setProjects((items) =>
                    items.some((item) => item.session_id === project.session_id) ? items : [...items, project],
                  )
                }
                onProjectsRefreshed={setProjects}
                onPreview={setPreviewProject}
                onOpenWorkflow={openProject}
                onCloseProject={disconnectProject}
              />
            )}
          </ErrorBoundary>
        </div>
        {ontologyWikiTerm !== null ? (
          <div className="sf-ontology-wiki-layer">
            <OntologyWiki
              capabilities={capabilities}
              initialTerm={ontologyWikiTerm}
              onClose={() => setOntologyWikiTerm(null)}
            />
          </div>
        ) : null}
      </main>
      {previewProject ? (
        <ProjectPreview
          project={previewProject}
          client={client}
          onOpenWorkflow={openProject}
          onClose={() => setPreviewProject(null)}
        />
      ) : null}
      {settingsOpen ? (
        <SettingsPane
          mode={theme}
          palette={palette}
          style={style}
          onMode={setTheme}
          onPalette={setPalette}
          onStyle={setStyle}
          onClose={() => setSettingsOpen(false)}
        />
      ) : null}
      {backendOpen ? (
        <BackendStatusPane
          state={serviceState}
          onClose={() => setBackendOpen(false)}
          endpoint={client.endpoint()}
          serviceSession={serviceSession}
        />
      ) : null}
      <NotificationToasts />
    </div>
  );
}
export default function App() {
  const [client] = useState(() => new streamfindApiClient());
  const [serviceState, setServiceState] = useState<ServiceState>('disconnected');
  const [serviceSession, setServiceSession] = useState<ServiceSession | null>(null);
  return (
    <BootstrapGate client={client} onState={setServiceState} onSession={setServiceSession}>
      <AppShell client={client} serviceState={serviceState} serviceSession={serviceSession} />
    </BootstrapGate>
  );
}
