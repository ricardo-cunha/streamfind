import type { BackendCapability, WorkflowDefinition } from '../../framework/backend/protocol';

function variableType(capability: BackendCapability): string {
  const output = capability.output_ports?.find((port) => port.schema?.type !== 'execution');
  const schema = output?.schema;
  return JSON.stringify([schema?.type || '', schema?.items?.type || '', output?.semantic_contract || '']);
}

export function declaredVariables(workflow: WorkflowDefinition, capabilities: BackendCapability[],
  typeOf?: BackendCapability): string[] {
  const byId = new Map(capabilities.map((capability) => [capability.canonical_id, capability]));
  const operations = [...workflow.operations, ...(workflow.subgraphs || []).flatMap((graph) => graph.operations)];
  const names = new Set<string>();
  for (const operation of operations) {
    const capability = byId.get(operation.operation);
    const name = operation.parameters?.name;
    if (capability?.variable_action !== 'create' || typeof name !== 'string' || !name.trim()) continue;
    if (!typeOf || variableType(capability) === variableType(typeOf)) names.add(name);
  }
  return [...names].sort((a, b) => a.localeCompare(b));
}

export function newVariableName(names: string[]): string {
  const used = new Set(names);
  let name = 'variable';
  for (let index = 2; used.has(name); index++) name = `variable_${index}`;
  return name;
}
