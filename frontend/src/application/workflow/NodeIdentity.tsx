import type { BackendCapability } from '../../framework/backend/protocol';
import type { CanvasNode } from './workflowModel';
import { workflowFunctionPath } from './workflowFunctionIcon';
import { nodeRoleInfo, variableCaption, type NodeRole } from './nodePresentation';

export function nodeProviderCaption(capability?: BackendCapability): string {
  const plugin = capability?.plugin_short_label?.trim() || capability?.plugin || 'Core';
  const module = capability?.module_short_label?.trim() ||
    capability?.module_id?.split('.').at(-1);
  return module && module.toLowerCase() !== plugin.toLowerCase() ? `${plugin} - ${module}` : plugin;
}

export function NodeRoleGlyph({ role }: { role: NodeRole }) {
  const paths = {
    operation: 'M10 3h4l.6 2.5 2 .9 2.2-1.3 2 3.5-1.9 1.7v2.3l1.9 1.7-2 3.5-2.2-1.3-2 .9L14 20h-4l-.6-2.6-2-.9-2.2 1.3-2-3.5 1.9-1.7v-2.3L3.2 8.6l2-3.5 2.2 1.3 2-.9L10 3Z',
    input: 'M14 4h6v16h-6M3 12h12m-5-5 5 5-5 5',
    output: 'M10 4H4v16h6m-1-8h12m-5-5 5 5-5 5',
    'variable-create': 'M12 5v14M5 12h14',
    'variable-read': 'M5 15v5h14v-5M12 4v11M8 8l4-4 4 4',
    'variable-write': 'M5 16v4h14v-4M12 3v12M8 11l4 4 4-4',
    function: workflowFunctionPath,
    control: 'M6 4v16M6 12h6a6 6 0 0 0 6-6V4M15 7l3-3 3 3M3 17l3 3 3-3',
    'boundary-input': 'M17 3v4m0 3v4m0 3v4M3 12h11M10 8l4 4-4 4',
    'boundary-output': 'M7 3v4m0 3v4m0 3v4m3-9h11m-4-4 4 4-4 4',
    conversion: 'M20 5v6h-6M4 19v-6h6M5 8a8 8 0 0 1 13-3l2 2M4 17l2 2a8 8 0 0 0 13-3',
    validation: 'M12 3l8 3v6c0 5-8 9-8 9s-8-4-8-9V6l8-3M8 12l3 3 5-6',
  };
  return (
    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="1.7"
      strokeLinecap="round" strokeLinejoin="round" aria-hidden="true" focusable="false">
      <path d={paths[role]} />
      {role === 'operation' ? <circle cx="12" cy="11.5" r="3" /> : null}
    </svg>
  );
}

export function NodeIdentity({ node, capability, role }: {
  node: CanvasNode;
  capability?: BackendCapability;
  role: NodeRole;
}) {
  const variable = variableCaption(role, node.parameters);
  const operation = capability?.label || node.title;
  const provider = nodeProviderCaption(capability);
  const providerDescription = [capability?.plugin_label, capability?.module_label].filter(Boolean).join(' - ');
  const functionVersion = node.subgraphCall
    ? `Workflow function ${node.subgraphCall.subgraph_id}, version ${node.subgraphCall.version}`
    : undefined;
  return (
    <div className="sf-node-identity">
      <div className="sf-node-identity-eyebrow">
        <span className="sf-node-role-label" title={providerDescription || undefined}>{provider}</span>
        <div className="sf-node-role-tile" title={functionVersion || nodeRoleInfo(role).label}>
          <NodeRoleGlyph role={role} />
        </div>
      </div>
      <strong className={`sf-node-title${variable ? ' sf-node-variable-name' : ''}`}
        title={functionVersion || variable || operation}>{variable || operation}</strong>
    </div>
  );
}
