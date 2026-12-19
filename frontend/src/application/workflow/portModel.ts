import type {
  BackendCapability,
  CapabilityParameter,
  CapabilityPort,
  JsonSchema,
} from '../../framework/backend/protocol';
import { schemaTypeLabel } from './parameterModel';

export type NodePort = {
  id: string;
  label: string;
  required?: boolean;
  multiple?: boolean;
  description?: string;
  table?: CapabilityPort['table'];
  semanticContract?: string;
  schema?: JsonSchema;
  representations?: string[];
  typeKey: string;
};

export type WorkflowOutputContext = {
  label?: string;
  definition?: string;
};

function supportsWorkflowOutputContext(capability: BackendCapability | undefined): boolean {
  return capability?.plugin === 'streamfind';
}

function outputContextParameterNames(
  capability: BackendCapability | undefined,
  port: NodePort,
): { label?: string; definition?: string } {
  const outputs = nodePorts(capability).outputs.filter((output) => !schemaTypes(output.schema).includes('execution'));
  if (schemaTypes(port.schema).includes('execution')) return {};
  const parameter = (name: string) => capability?.parameters.find((candidate) => candidate.name === name);
  const specificLabel = `${port.id}_pref_label`;
  const specificDefinition = `${port.id}_definition`;
  return {
    label: parameter(specificLabel)
      ? specificLabel
      : outputs.length === 1 && parameter('pref_label')
        ? 'pref_label'
        : undefined,
    definition: parameter(specificDefinition)
      ? specificDefinition
      : outputs.length === 1 && parameter('definition')
        ? 'definition'
        : undefined,
  };
}

/** Custom output context is workflow-specific and only supported by generic core operations. */
export function workflowOutputContext(
  capability: BackendCapability | undefined,
  port: NodePort,
  parameters: Record<string, unknown> = {},
): WorkflowOutputContext {
  if (!supportsWorkflowOutputContext(capability)) return {};
  const names = outputContextParameterNames(capability, port);
  const configured = (name: string | undefined): string | undefined => {
    if (!name || !Object.prototype.hasOwnProperty.call(parameters, name)) return undefined;
    const value = parameters[name];
    return typeof value === 'string' && value.trim() ? value.trim() : undefined;
  };
  const label = configured(names.label);
  const definition = configured(names.definition);
  return {
    ...(label ? { label } : {}),
    ...(definition ? { definition } : {}),
  };
}

export function outputPortPresentation(
  capability: BackendCapability | undefined,
  port: NodePort,
  parameters: Record<string, unknown> = {},
): NodePort {
  if (!supportsWorkflowOutputContext(capability)) return port;
  const parameter = (name: string) => capability?.parameters.find((candidate) => candidate.name === name);
  const configured = (name: string): string | undefined => {
    const value = parameters[name] ?? parameter(name)?.default;
    if (typeof value !== 'string' || !value.trim()) return undefined;
    return value.trim();
  };
  const names = outputContextParameterNames(capability, port);
  const label = names.label ? configured(names.label) : undefined;
  const description = names.definition ? configured(names.definition) : undefined;
  return {
    ...port,
    ...(label ? { label } : {}),
    ...(description ? { description } : {}),
  };
}

/** Show workflow output context on a generic core input fed by a single connection. */
export function connectedInputPortPresentation(
  capability: BackendCapability | undefined,
  port: NodePort,
  sourcePort: NodePort | undefined,
): NodePort {
  if (!supportsWorkflowOutputContext(capability) || !sourcePort) return port;
  return {
    ...port,
    label: sourcePort.label,
    ...(sourcePort.description ? { description: sourcePort.description } : {}),
  };
}

export function portTypeKey(port: CapabilityPort | NodePort): string {
  const contract =
    'semanticContract' in port
      ? port.semanticContract
      : 'semantic_contract' in port
        ? port.semantic_contract
        : undefined;
  const representations = 'representations' in port ? port.representations : undefined;
  if (port.schema?.type) {
    const schemaType = Array.isArray(port.schema.type) ? port.schema.type.join('|') : port.schema.type;
    const portKind = schemaType === 'array' || schemaType === 'json' || schemaType === 'object'
      ? 'structured_value'
      : schemaType;
    if (contract) return `${portKind}:${contract}`;
    return portKind;
  }
  if (contract) return contract;
  if (representations?.length) return representations.slice().sort().join('|');
  return 'unknown';
}

export function visualPortTypeKey(port: NodePort): string {
  const schemaType = Array.isArray(port.schema?.type) ? port.schema.type[0] : port.schema?.type;
  if (schemaType === 'execution') return 'execution';
  if (schemaType === 'array') return schemaTypeLabel(port.schema);
  if (schemaType === 'json' || schemaType === 'object') return 'json';
  if (schemaType === 'table') return 'table';
  return port.typeKey;
}

export function parameterTypeKey(parameter: CapabilityParameter): string {
  const type = Array.isArray(parameter.schema.type) ? parameter.schema.type.join('|') : parameter.schema.type;
  if (type === 'table') return 'table';
  if (type === 'array') return schemaTypeLabel(parameter.schema);
  if (type === 'object') return 'object';
  return type || 'unknown';
}

export function schemaShape(schema: JsonSchema | undefined): string {
  if (!schema) return '';
  const normalized: Record<string, unknown> = {};
  const schemaType = schema.type ?? (schema.properties ? 'table' : undefined);
  for (const key of ['type', 'properties', 'items', 'required', 'additionalProperties', 'enum']) {
    if (key === 'type' && schemaType !== undefined) normalized.type = schemaType;
    if (key === 'additionalProperties' && schemaType === 'table') continue;
    if (schema[key] !== undefined) normalized[key] = schema[key];
  }
  if (normalized.properties && typeof normalized.properties === 'object') {
    normalized.properties = Object.fromEntries(
      Object.entries(normalized.properties as Record<string, unknown>)
        .sort(([left], [right]) => left.localeCompare(right))
        .map(([key, value]) => {
          const property = value as JsonSchema;
          const columnSchema =
            normalized.type === 'table' && property.type === 'array' && property.items ? property.items : property;
          return [key, schemaShape(columnSchema)];
        }),
    );
  }
  if (normalized.items && typeof normalized.items === 'object')
    normalized.items = schemaShape(normalized.items as JsonSchema);
  return JSON.stringify(normalized);
}

function schemaTypes(schema: JsonSchema | undefined): string[] {
  if (!schema) return [];
  if (typeof schema.type === 'string') return [schema.type];
  if (Array.isArray(schema.type)) return schema.type.filter((type): type is string => typeof type === 'string');
  return [];
}

function normalizedBaseType(type: string): string {
  return type === 'number' ? 'real' : type;
}

function schemaTypesCompatible(source: string, target: string): boolean {
  return normalizedBaseType(source) === normalizedBaseType(target);
}

function parameterTypesCompatible(source: string, target: string): boolean {
  return schemaTypesCompatible(source, target) || (source === 'path' && target === 'string');
}

function arrayItemsCompatible(source: JsonSchema, target: JsonSchema): boolean {
  const sourceItems = source.items;
  const targetItems = target.items;
  if (!targetItems) return true;
  if (!sourceItems) return false;
  const sourceTypes = schemaTypes(sourceItems);
  const targetTypes = schemaTypes(targetItems);
  if (targetTypes.length === 0) return true;
  if (sourceTypes.length === 0) return false;
  if (!sourceTypes.every((sourceType) =>
    targetTypes.some((targetType) => schemaTypesCompatible(sourceType, targetType)),
  )) return false;
  return !targetTypes.includes('array') || arrayItemsCompatible(sourceItems, targetItems);
}

function schemaTypeSetsCompatible(sourceTypes: string[], targetTypes: string[]): boolean {
  return sourceTypes.length > 0 && targetTypes.length > 0 && sourceTypes.every((sourceType) =>
    targetTypes.some((targetType) => schemaTypesCompatible(sourceType, targetType)),
  );
}

export function typeIcon(typeKey: string): string {
  const type = typeKey.toLowerCase();
  if (type === 'execution' || type.startsWith('execution:')) return 'fa-solid fa-code-branch';
  if (type === 'table') return 'fa-solid fa-table';
  if (type.startsWith('array<')) {
    if (type.includes('integer') || type.includes('number') || type.includes('real') || type.includes('double'))
      return 'fa-solid fa-list-ol';
    if (type.includes('boolean')) return 'fa-solid fa-list-check';
    if (type.includes('string') || type.includes('varchar')) return 'fa-solid fa-list';
    return 'fa-solid fa-layer-group';
  }
  if (type.includes('json') || type.includes('object') || type.includes('array') || type.includes('structured_value'))
    return 'fa-solid fa-code';
  if (type.includes('table') || type.includes('result')) return 'fa-solid fa-table';
  if (type.includes('path') || type.includes('file')) return 'fa-solid fa-file';
  if (type.includes('bool')) return 'fa-solid fa-toggle-on';
  if (type.includes('int') || type.includes('real') || type.includes('float') || type.includes('double'))
    return 'fa-solid fa-hashtag';
  if (type.includes('string') || type.includes('text') || type.includes('varchar')) return 'fa-solid fa-font';
  return 'fa-solid fa-circle-nodes';
}

export function typeClass(typeKey: string): string {
  const type = typeKey.toLowerCase();
  if (type === 'execution' || type.startsWith('execution:')) return 'sf-port-type-execution';
  if (type === 'table') return 'sf-port-type-table';
  if (type.startsWith('array<')) {
    if (type.includes('integer') || type.includes('number') || type.includes('real') || type.includes('double'))
      return 'sf-port-type-array-number';
    if (type.includes('boolean')) return 'sf-port-type-array-boolean';
    if (type.includes('string') || type.includes('varchar')) return 'sf-port-type-array-string';
    return 'sf-port-type-array-structured';
  }
  if (type.includes('json') || type.includes('object') || type.includes('array') || type.includes('structured_value'))
    return 'sf-port-type-json';
  if (type.includes('table') || type.includes('result')) return 'sf-port-type-table';
  if (type.includes('path') || type.includes('file')) return 'sf-port-type-path';
  if (type.includes('bool')) return 'sf-port-type-boolean';
  if (type.includes('int') || type.includes('real') || type.includes('float') || type.includes('double'))
    return 'sf-port-type-number';
  if (type.includes('string') || type.includes('text') || type.includes('varchar')) return 'sf-port-type-string';
  return 'sf-port-type-unknown';
}

export function connectionTypeClass(typeKey: string, portId: string): string {
  const base = typeClass(typeKey);
  if (base !== 'sf-port-type-execution') return base;
  if (portId === 'true') return `${base} sf-execution-true`;
  if (portId === 'false') return `${base} sf-execution-false`;
  return base;
}

export function nodePorts(capability: BackendCapability | undefined): { inputs: NodePort[]; outputs: NodePort[] } {
  const canvas = capability?.canvas;
  const mergePorts = (...groups: Array<CapabilityPort[] | undefined>): CapabilityPort[] => {
    const ports = new Map<string, CapabilityPort>();
    groups
      .flatMap((group) => group || [])
      .forEach((port) => {
        if (!ports.has(port.id)) ports.set(port.id, port);
        else ports.set(port.id, { ...ports.get(port.id), ...port });
      });
    return [...ports.values()];
  };
  const inputPorts = mergePorts(canvas?.input_ports, capability?.input_ports, capability?.inputs);
  const outputPorts = mergePorts(
    (canvas as { output_ports?: CapabilityPort[] } | undefined)?.output_ports,
    capability?.output_ports,
    capability?.outputs,
  );
  const mapPort = (port: CapabilityPort, required?: boolean): NodePort => ({
    id: port.id,
    label: port.label || port.id,
    required,
    multiple: port.multiple === true || port.cardinality === 'many',
    description: port.description || port.schema?.description,
    table: port.table,
    semanticContract: port.semantic_contract,
    schema: port.schema,
    representations: port.representations,
    typeKey: portTypeKey(port),
  });
  return {
    inputs: inputPorts.map((port: CapabilityPort) => mapPort(port, port.required ?? port.optional !== true)),
    outputs: outputPorts.map((port: CapabilityPort) => mapPort(port)),
  };
}

export function portMatchesParameter(sourcePort: NodePort, parameter: CapabilityParameter): boolean {
  const sourceTypes = schemaTypes(sourcePort.schema);
  const parameterTypes = schemaTypes(parameter.schema);
  if (sourceTypes.length === 0 || parameterTypes.length === 0) return false;
  if (sourceTypes.includes('table') || parameterTypes.includes('table'))
    return sourceTypes.includes('table') && parameterTypes.includes('table');
  const sourceIsGenericJsonValue = sourcePort.schema?.['x-streamfind-json-value'] === true;
  const parameterIsGenericJsonValue = parameter.schema['x-streamfind-json-value'] === true;
  if (parameter.schema['x-streamfind-accept-scalar-conversion'] === true)
    return scalarConversionSource(sourceTypes, sourcePort.schema);
  const parameterContract =
    parameter.semantic_contract ||
    (typeof parameter.schema['x-streamfind-semantic-contract'] === 'string'
      ? parameter.schema['x-streamfind-semantic-contract']
      : undefined);
  const contractsMatch = !parameterContract || sourcePort.semanticContract === parameterContract;
  if (!contractsMatch) return false;
  if (parameterIsGenericJsonValue) {
    if (!sourceTypes.every((type) => type === 'json' || type === 'object' || type === 'array')) return false;
    const sourceIsStructured = sourceTypes.some((type) => type === 'array' || type === 'object' ||
      (type === 'json' && !sourceIsGenericJsonValue));
    return sourceIsGenericJsonValue || !sourceIsStructured || parameter.schema['x-streamfind-allow-structured-value'] === true;
  }
  if (sourceIsGenericJsonValue) return false;
  const compatible = sourceTypes.length > 0 && parameterTypes.length > 0 && sourceTypes.every((sourceType) =>
    parameterTypes.some((targetType) => parameterTypesCompatible(sourceType, targetType)),
  );
  if (!compatible) return false;
  if (sourceTypes.includes('array') && parameterTypes.includes('array') &&
      !arrayItemsCompatible(sourcePort.schema as JsonSchema, parameter.schema)) return false;
  if (sourceTypes.includes('object') || parameterTypes.includes('object'))
    return schemaShape(sourcePort.schema) === schemaShape(parameter.schema);
  return true;
}

function scalarConversionSource(types: string[], schema: JsonSchema | undefined): boolean {
  return types.length > 0 && types.every((type) =>
    ['integer', 'real', 'number', 'boolean', 'string', 'path', 'json'].includes(type)) &&
    (schema?.['x-streamfind-allow-structured-value'] !== true || types.every((type) => type === 'json'));
}

export function portMatchesPort(sourcePort: NodePort, targetPort: NodePort): boolean {
  const sourceTypes = schemaTypes(sourcePort.schema);
  const targetTypes = schemaTypes(targetPort.schema);
  if (sourceTypes.length === 0 || targetTypes.length === 0) return false;
  if (sourceTypes.includes('execution') || targetTypes.includes('execution'))
    return sourceTypes.length === 1 && targetTypes.length === 1 &&
      sourceTypes[0] === 'execution' && targetTypes[0] === 'execution';
  if (sourceTypes.includes('table') || targetTypes.includes('table'))
    return sourceTypes.includes('table') && targetTypes.includes('table');
  if (targetPort.schema?.['x-streamfind-accept-scalar-conversion'] === true)
    return scalarConversionSource(sourceTypes, sourcePort.schema);
  if (targetPort.schema?.['x-streamfind-allow-any-array'] === true) {
    return sourceTypes.includes('array');
  }
  const sourceIsGenericJsonValue = sourcePort.schema?.['x-streamfind-json-value'] === true;
  const targetIsGenericJsonValue = targetPort.schema?.['x-streamfind-json-value'] === true;
  if (targetPort.semanticContract === 'json' && targetTypes.length === 1 && targetTypes[0] === 'json' &&
      sourceTypes.length === 1 && sourceTypes[0] === 'json') return true;
  if (sourceIsGenericJsonValue && !targetIsGenericJsonValue) return false;
  if (targetIsGenericJsonValue) {
    if (!sourceTypes.every((type) => type === 'json' || type === 'object' || type === 'array')) return false;
    const sourceIsStructured = sourceTypes.some((type) => type === 'array' || type === 'object' ||
      (type === 'json' && !sourceIsGenericJsonValue));
    return sourceIsGenericJsonValue || !sourceIsStructured ||
      targetPort.schema?.['x-streamfind-allow-structured-value'] === true;
  }
  const typedArrayTarget = targetTypes.includes('array') &&
    ['string_array', 'integer_array', 'real_array', 'boolean_array'].includes(targetPort.semanticContract ?? '');
  if (!typedArrayTarget && sourcePort.semanticContract && targetPort.semanticContract &&
      sourcePort.semanticContract !== targetPort.semanticContract) return false;
  const compatible = schemaTypeSetsCompatible(sourceTypes, targetTypes);
  if (!compatible) return false;
  if (sourceTypes.includes('array') && targetTypes.includes('array'))
    return arrayItemsCompatible(sourcePort.schema as JsonSchema, targetPort.schema as JsonSchema);
  if (sourceTypes.includes('object') && targetTypes.includes('object'))
    return schemaShape(sourcePort.schema) === schemaShape(targetPort.schema);
  return true;
}
