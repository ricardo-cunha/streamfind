import type { BackendCapability, ServiceCapabilities } from '../../framework/backend/protocol';
import type { CanvasNodeKind } from './workflowModel';

export type NodeTemplate = {
  id: string;
  kind: Exclude<CanvasNodeKind, 'project'>;
  title: string;
  description: string;
  icon: string;
  outputsToCanvas: boolean;
  capabilityId?: string;
  projectEntry?: boolean;
  plugin?: string;
  pluginLabel?: string;
  module?: string;
  moduleLabel?: string;
  subgraph?: { id: string; version: number };
};

export type DocumentationFocus = { section: 'inputs' | 'outputs' | 'parameters'; key: string };

export function operationDeckDensity(title: string, metadata: string): 'regular' | 'compact' | 'dense' {
  const totalLength = title.length + metadata.length;
  if (title.length > 36 || totalLength > 78) return 'dense';
  if (title.length > 25 || totalLength > 58) return 'compact';
  return 'regular';
}

export function capabilityTemplates(capabilities: ServiceCapabilities): NodeTemplate[] {
  const workflowConstructs = capabilities.operations.filter((capability) =>
    capability.kind === 'operation' && capability.exposed !== false &&
      capability.interface?.invocation_model === 'workflow_construct');
  return [
    ...capabilities.operations
    .filter((capability) => capability.kind === 'operation' &&
      capability.exposed !== false && capability.executable !== false &&
      capability.interface?.invocation_model !== 'workflow_construct')
    .map((capability: BackendCapability) => ({
      id: capability.canonical_id,
      kind: 'operation' as const,
      title: capability.label,
      description: capability.definition,
      icon: capability.kind === 'operation' ? 'fa-solid fa-bolt' : 'fa-solid fa-gears',
      outputsToCanvas: capability.kind === 'operation',
      capabilityId: capability.canonical_id,
      projectEntry: capability.project_entry === true,
      plugin: capability.plugin,
      pluginLabel: capability.plugin_label,
      module: capability.module_id,
      moduleLabel: capability.module_label,
    })),
    ...workflowConstructs.flatMap((capability): NodeTemplate[] => {
      if (capability.canonical_id === 'streamfind.controls.for_each') return [{
          id: capability.canonical_id,
          kind: 'for_each' as const,
          title: capability.label,
          description: capability.definition,
          icon: 'fa-solid fa-repeat',
          outputsToCanvas: true,
          capabilityId: capability.canonical_id,
          plugin: capability.plugin,
          pluginLabel: capability.plugin_label,
          module: capability.module_id,
          moduleLabel: capability.module_label,
        }];
      if (capability.canonical_id === 'streamfind.controls.if') return [{
            id: capability.canonical_id,
            kind: 'if' as const,
            title: capability.label,
            description: capability.definition,
            icon: 'fa-solid fa-code-branch',
            outputsToCanvas: true,
            capabilityId: capability.canonical_id,
            plugin: capability.plugin,
            pluginLabel: capability.plugin_label,
            module: capability.module_id,
            moduleLabel: capability.module_label,
          }];
      // Function definitions are added separately to the picker.
      return [];
    }),
  ];
}
