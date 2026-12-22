import { declaredVariables, newVariableName } from './workflow/variableModel';
import {
  Fragment,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
  useCallback,
  type ChangeEvent,
  type MouseEvent as ReactMouseEvent,
  type CSSProperties,
  type ComponentProps,
} from 'react';
import { streamfindApiClient, type ResultRecord, type ProjectSession } from '../framework/backend/streamfindApiClient';
import type { JsonValue, streamfindEvent, WorkflowMetadata } from '../framework/backend/protocol';
import { LoadingLogo } from '../framework/ui/LoadingLogo';

import { ParameterWorkspaceWindow } from './ParameterWorkspaceWindow';
import { CanvasControlIcon } from './workflow/CanvasControlIcon';
import { ResultWorkspaceWindow } from './ResultWorkspaceWindow';
import { anchorChildPath, anchorIterations, anchorResultLoopPath, anchorResults, scopedExecutionContext, type AnchorScope } from './results/anchorResults';
import { latestPublishedResult, resultSourceKey } from '../framework/artifacts/liveResult';
import { WorkspaceWindow, WorkspaceWindowsProvider, useWorkspaceWindows } from '../framework/windows/WorkspaceWindows';
import { subscribeAppNotifications } from '../framework/notifications/notificationBus';
import { pluginClassName, pluginColor } from '../framework/theme/pluginColors';

import { frontendPluginApi, frontendPluginRegistry } from '../framework/plugins/FrontendPluginRegistry';
import {
  canvasWorkflow,
  canvasSnapshotFingerprint,
  canvasNodeNumbers,
  collectForEachBodyDefinition,
  extractWorkflowFunction,
  exportWorkflowFunction,
  importWorkflowFunction,
  connectionOrderMarkerPosition,
  nextCanvasNodeNumber,
  redoCanvasHistory,
  recordCanvasHistory,
  type CanvasHistoryState,
  undoCanvasHistory,
  workflowFingerprint,
  forEachNodePorts,
  subgraphNodePorts,
  ifNodePorts,
  parameterSectionExpanded,
  LOOP_INPUT_NODE_ID,
  LOOP_OUTPUT_NODE_ID,
  workflowToCanvas,
  type CanvasEdge,
  type CanvasHistorySnapshot,
  type CanvasLogLine,
  type CanvasNode,
  type CanvasWorkflowStructures,
  type ConnectionDraft,
  type Interaction,
  type Point,
} from './workflow/workflowModel';
import {
  defaultParameters,
  fileParameterExtensions,
  isFileListParameter,
  isJsonParameter,
  isSimplePathParameter,
  isTableParameter,
  parameterInputValue,
  scalarInputValue,
  schemaTypeLabel,
  wireParameters,
} from './workflow/parameterModel';
import {
  connectedInputPortPresentation,
  connectionTypeClass,
  nodePorts,
  parameterTypeKey,
  portMatchesParameter,
  portMatchesPort,
  outputPortPresentation,
  workflowOutputContext,
  typeClass,
  typeIcon,
  visualPortTypeKey,
  type NodePort,
} from './workflow/portModel';
import { edgeTypeKey, portPosition } from './workflow/portGeometry';
import { arrangeCanvasNodes, fitCanvasNodes, MIN_CANVAS_SCALE } from './workflow/canvasLayout';
import { canvasNodeCapability } from './workflow/canvasCapability';
import { nodeRole, nodeRoleLegend } from './workflow/nodePresentation';
import { NodeIdentity, NodeRoleGlyph } from './workflow/NodeIdentity';
import {
  CANVAS_WORLD_HEIGHT,
  CANVAS_WORLD_WIDTH,
  connectedNodePosition,
  GRID_SIZE,
  NODE_HEIGHT,
  NODE_WIDTH,
} from './workflow/canvasGeometry';
import {
  capabilityTemplates,
  operationDeckDensity,
  type DocumentationFocus,
  type NodeTemplate,
} from './workflow/capabilityModel';
import { ontologyPortTerm, parameterOntologyDetails, portOntologyDetails } from './workflow/ontologyModel';
import {
  artifactContractMatches,
  artifactSummary,
  displayResultId,
  isJsonArtifact,
} from './results/artifactDisplay';
import type {
  BackendCapability,
  CapabilityParameter,
  JsonSchema,
  ServiceCapabilities,
  WorkflowDefinition,
  WorkflowSubgraphDefinition,
  WorkflowState,
  RuntimeWorker,
} from '../framework/backend/protocol';

function forEachBodyBoundaryNodes(
  definition: WorkflowSubgraphDefinition,
  capabilities: ServiceCapabilities,
  isFunction = false,
  bodyNodes: CanvasNode[] = [],
): CanvasNode[] {
  const inputCapability = capabilities.operations.find((candidate) =>
    candidate.canonical_id === 'streamfind.controls.loop_inputs');
  const outputCapability = capabilities.operations.find((candidate) =>
    candidate.canonical_id === 'streamfind.controls.loop_outputs');
  const outputPorts = (isFunction ? subgraphNodePorts(definition) :
    forEachNodePorts(definition, capabilities)).outputs.map((output) => ({
    ...output,
    id: output.id.slice('output:'.length),
    direction: 'input' as const,
    required: true,
  }));
  return [
    {
      id: LOOP_INPUT_NODE_ID,
      kind: 'subgraph_input',
      title: isFunction ? 'Workflow inputs' : inputCapability?.label || 'Loop inputs',
      description: isFunction ? 'Typed values supplied by the calling workflow.' : inputCapability?.definition || '',
      x: definition.input_node_position?.x ?? (bodyNodes.length ? Math.min(...bodyNodes.map((node) => node.x)) - 380 : 80),
      y: definition.input_node_position?.y ?? (bodyNodes[0]?.y ?? 180),
      outputsToCanvas: true,
      ...(isFunction ? {} : { capabilityId: inputCapability?.canonical_id || 'streamfind.controls.loop_inputs' }),
      dynamicPorts: {
        inputs: [],
        outputs: definition.inputs.map((input) => ({
          id: input.id,
          label: input.pref_label || input.id,
          description: input.definition,
          direction: 'output' as const,
          schema: input.schema,
        })),
      },
    },
    {
      id: LOOP_OUTPUT_NODE_ID,
      kind: 'subgraph_output',
      title: isFunction ? 'Workflow outputs' : outputCapability?.label || 'Loop outputs',
      description: isFunction ? 'Typed values returned to the calling workflow.' : outputCapability?.definition || '',
      x: definition.output_node_position?.x ?? (bodyNodes.length ? Math.max(...bodyNodes.map((node) => node.x)) + 380 : 1060),
      y: definition.output_node_position?.y ?? (bodyNodes.at(-1)?.y ?? 180),
      outputsToCanvas: false,
      ...(isFunction ? {} : { capabilityId: outputCapability?.canonical_id || 'streamfind.controls.loop_outputs' }),
      dynamicPorts: {
        inputs: outputPorts,
        outputs: [],
      },
    },
  ];
}

function captureLabel(label: string, inputId: string): string {
  return ['value', 'text'].includes(label.trim().toLocaleLowerCase()) ? inputId : label;
}

type SubgraphEditor = {
  nodeId: string;
  subgraphId: string;
  rootNodes: CanvasNode[];
  rootEdges: CanvasEdge[];
  definition: WorkflowSubgraphDefinition;
  viewport: { scale: number; offset: Point };
  isFunction?: boolean;
  parent?: SubgraphEditor;
};

function forEachCaptureInputId(inputs: WorkflowSubgraphDefinition['inputs']): string {
  const base = 'value';
  const existing = new Set(inputs.map((input) => input.id));
  let candidate = base;
  let suffix = 2;
  while (existing.has(candidate)) candidate = `${base}_${suffix++}`;
  return candidate;
}

export default function CanvasShell(props: ComponentProps<typeof CanvasShellContent>) {
  return <WorkspaceWindowsProvider><CanvasShellContent {...props} /></WorkspaceWindowsProvider>;
}

function CanvasShellContent({
  project,
  capabilities,
  surface,
  client,
  onProjectHub,
  onOpenOntologyWiki,
}: {
  project: ProjectSession;
  capabilities: ServiceCapabilities;
  surface: 'workflow' | 'explorer';
  client?: streamfindApiClient;
  onProjectHub?: () => void;
  onOpenOntologyWiki?: (term?: string) => void;
}) {
  const pluginApi = useMemo(() => (client ? frontendPluginApi(client) : undefined), [client]);
  const capabilitiesRef = useRef(capabilities);
  capabilitiesRef.current = capabilities;
  const canvasRef = useRef<HTMLDivElement | null>(null);
  const workflowFileInputRef = useRef<HTMLInputElement | null>(null);
  const functionFileInputRef = useRef<HTMLInputElement | null>(null);
  const nextId = useRef(1);
  const cancelledOperationIdsRef = useRef(new Set<string>());
  const [nodes, setNodes] = useState<CanvasNode[]>([]);
  const nodesRef = useRef<CanvasNode[]>([]);
  const [edges, setEdges] = useState<CanvasEdge[]>([]);
  const [scale, setScale] = useState(1);
  const [offset, setOffset] = useState<Point>({ x: 0, y: 0 });
  const initialViewportFittedRef = useRef(false);
  const pendingSubgraphViewport = useRef<'fit' | { scale: number; offset: Point } | null>(null);
  const arrangeAfterCollapseRef = useRef(false);
  const [worldSize, setWorldSize] = useState({ width: CANVAS_WORLD_WIDTH, height: CANVAS_WORLD_HEIGHT });
  const worldSizeRef = useRef({ width: CANVAS_WORLD_WIDTH, height: CANVAS_WORLD_HEIGHT });
  const viewportRef = useRef({ offset, scale });
  useEffect(() => {
    viewportRef.current = { offset, scale };
  }, [offset, scale]);
  useEffect(() => {
    worldSizeRef.current = worldSize;
  }, [worldSize]);
  const canvasWorldSize = useMemo(() => {
    const maximumX = Math.max(NODE_WIDTH, ...nodes.map((node) => node.x + NODE_WIDTH));
    const maximumY = Math.max(NODE_HEIGHT, ...nodes.map((node) => node.y + NODE_HEIGHT));
    return {
      width: Math.max(CANVAS_WORLD_WIDTH, worldSize.width, maximumX + 800),
      height: Math.max(CANVAS_WORLD_HEIGHT, worldSize.height, maximumY + 600),
    };
  }, [nodes, worldSize]);
  const [interaction, setInteraction] = useState<Interaction | null>(null);
  const [selectedNodeIds, setSelectedNodeIds] = useState<string[]>([]);
  const [selectionBox, setSelectionBox] = useState<{ x: number; y: number; width: number; height: number } | null>(
    null,
  );
  const rightDragRef = useRef<{ start: Point; moved: boolean } | null>(null);
  const suppressContextMenuRef = useRef(false);
  const dragPointerRef = useRef<{ clientX: number; clientY: number } | null>(null);
  const dragFrameRef = useRef<number | null>(null);
  const dragExpandedEdgesRef = useRef({ left: false, right: false, top: false, bottom: false });
  const [connection, setConnectionState] = useState<ConnectionDraft | null>(null);
  const connectionRef = useRef<ConnectionDraft | null>(null);
  const setConnection = useCallback((next: ConnectionDraft | null) => {
    connectionRef.current = next;
    setConnectionState(next);
  }, []);
  const pendingConnectionRef = useRef<{
    source: string;
    sourcePort: string;
    startX: number;
    startY: number;
  } | null>(null);
  const [picker, setPicker] = useState<(Point & { source?: string; sourcePort?: string }) | null>(null);
  const [pickerCapabilityId, setPickerCapabilityId] = useState<string | null>(null);
  const [parameterWindows, setParameterWindows] = useState<Array<{
    id: string; nodeId: string; scopeId?: string; nodeNumber?: string; nodeTitle: string; parameter: CapabilityParameter; value: unknown;
  }>>([]);  const [workflowMetadata, set_workflow_metadata] = useState<Partial<WorkflowMetadata>>({});
  const [workflowStructures, setWorkflowStructures] = useState<CanvasWorkflowStructures>({ subgraphs: [] });
  const [metadataEditorOpen, setMetadataEditorOpen] = useState(false);
  const [metadataEditorText, setMetadataEditorText] = useState('');
  const [metadataEditorError, setMetadataEditorError] = useState<string | null>(null);
  const [gridVisible, setGridVisible] = useState(false);
  const [roleLegendVisible, setRoleLegendVisible] = useState(false);
  const [workflowState, setWorkflowState] = useState<WorkflowState>('idle');
  const [activeWorker, setActiveWorker] = useState<RuntimeWorker | null>(null);
  const activeWorkerRef = useRef<RuntimeWorker | null>(null);
  const [loopEditor, setLoopEditor] = useState<SubgraphEditor | null>(null);
  const [functionInterfaceText, setFunctionInterfaceText] = useState<string | null>(null);
  const [functionInterfaceError, setFunctionInterfaceError] = useState<string | null>(null);
  const [functionCreation, setFunctionCreation] = useState<'empty' | 'selection' | null>(null);
  const [functionIdentifier, setFunctionIdentifier] = useState('');
  const [functionCreationError, setFunctionCreationError] = useState<string | null>(null);
  const [cancellingNodeId, setCancellingNodeId] = useState<string | null>(null);
  const [, setWorkflowProgress] = useState({ completed: 0, total: 0, current_step: 0 });
  const workflowExecutionIdRef = useRef<string | null>(null);
  const [workflowBusy, setWorkflowBusy] = useState(false);
  const [savingWorkflow, setSavingWorkflow] = useState(false);
  const [artifactCleanupNode, setArtifactCleanupNode] = useState<CanvasNode | null>(null);
  const [artifactCleanupBusy, setArtifactCleanupBusy] = useState(false);
  const [workflowRevision, setWorkflowRevision] = useState(1);
  const [workflowDefinitionRevision, setWorkflowDefinitionRevision] = useState(1);
  const [workflowReloadNonce, setWorkflowReloadNonce] = useState(0);
  const workflowLoadKey = `${surface}:${project.session_id}:${workflowReloadNonce}`;
  const [loadedWorkflowKey, setLoadedWorkflowKey] = useState<string | null>(
    surface !== 'workflow' || !client ? workflowLoadKey : null,
  );
  const workflowLoaded = surface !== 'workflow' || !client || loadedWorkflowKey === workflowLoadKey;
  const [savedWorkflowFingerprint, setSavedWorkflowFingerprint] = useState<string | null>(null);
  const currentWorkflowFingerprintRef = useRef('');
  const workflowDirtyRef = useRef(false);
  const savingWorkflowRef = useRef(false);
  const artifactsLoadedRef = useRef(false);
  const currentResultsRef = useRef<ResultRecord[]>([]);
  const artifactsRefreshInFlightRef = useRef<Promise<ResultRecord[]> | null>(null);
  const refreshArtifactsRef = useRef<(force?: boolean) => Promise<ResultRecord[]>>(() => Promise.resolve([]));
  const artifactsRefreshPendingRef = useRef<{
    promise: Promise<ResultRecord[]>;
    resolve: (results: ResultRecord[]) => void;
    reject: (reason?: unknown) => void;
  } | null>(null);

  const [selectedNodeId, setSelectedNodeId] = useState<string | null>(null);
  const [documentationFocus, setDocumentationFocus] = useState<DocumentationFocus | null>(null);
  const [selectedEdgeId, setSelectedEdgeId] = useState<string | null>(null);
  const lastStatusRef = useRef<{ message: string; timestamp: number } | null>(null);
  const recentEventRef = useRef<Map<string, number>>(new Map());
  const seenEventIdsRef = useRef<Set<number>>(new Set());
  const [paletteSearch, setPaletteSearch] = useState('');
  const [paletteModule, setPaletteModule] = useState('');
  const [anchorCenters, setAnchorCenters] = useState<Record<string, Point>>({});
  const anchorCentersRef = useRef<Record<string, Point>>({});
  const [status, setStatusState] = useState(
    surface === 'workflow' ? 'Drag an output connector to a compatible input connector.' : 'Workflow canvas',
  );
  const [activityLog, setActivityLog] = useState<CanvasLogLine[]>([]);
  const [logCopied, setLogCopied] = useState(false);
  const logSequenceRef = useRef(0);
  const activityLogFeedRef = useRef<HTMLDivElement | null>(null);
  const [currentResults, setCurrentArtifacts] = useState<ResultRecord[]>([]);
  const [anchorInventory, setAnchorInventory] = useState<ResultRecord[]>([]);
  const anchorInventoryRequest = useRef(0);
  const anchorInventoryLoaded = useRef(false);
  const [anchorIteration, setAnchorIteration] = useState<Record<string, number>>({});
  const [anchorResultSelection, setAnchorResultSelection] = useState<Record<string, string>>({});
  const [nodeOutputResultIds, setNodeOutputResultIds] = useState<Record<string, Record<string, string>>>({});
  const [variableOutputs, setVariableOutputs] = useState<import('../framework/backend/protocol').VariableOutputBinding[]>([]);
  const [resultWindows, setResultWindows] = useState<Array<{
    id: string; nodeNumber?: string; title: string; artifact: ResultRecord; mode: 'table' | 'default'; viewerId: string | null; viewerName?: string;
  }>>([]);
  const workspaceWindows = useWorkspaceWindows();
  const nestedViewerOpen = resultWindows.some((entry) => Boolean(entry.artifact.scope_path));
  const [hoveredOutputAnchor, setHoveredOutputAnchor] = useState<string | null>(null);
  const outputHoverTimeoutRef = useRef<number | null>(null);

  useEffect(() => {
    nodesRef.current = nodes;
  }, [nodes]);

  const openArtifactViewer = (artifact: ResultRecord, mode: 'table' | 'default', viewerId: string | null = null, nodeId?: string, title?: string) => {
    const id = 'result:' + resultSourceKey(artifact) + ':' + (viewerId ?? mode);
    if (resultWindows.some((entry) => entry.id === id)) { workspaceWindows?.activate(id); return; }
    const number = nodeId ? nodeNumbers.get(nodeId) : undefined;
    setResultWindows((current) => [...current, {
      id, artifact, mode, viewerId, title: title || artifact.contract_id,
      viewerName: viewerId ? artifactViewers(artifact).find((viewer) => viewer.id === viewerId)?.label : undefined,
      nodeNumber: number === undefined ? undefined : String(number),
    }]);
  };
  const artifactViewers = (artifact: ResultRecord) => {
    const pluginId =
      capabilities.operations.find((operation) => operation.canonical_id === artifact.producer_operation)?.plugin ?? 'core';
    return frontendPluginRegistry.compatibleArtifactViewers(pluginId, {
      semanticType: artifact.contract_id,
      representation: artifact.representation,
      artifact: artifact.artifact,
    });
  };
  const openDefaultArtifactViewer = (artifact: ResultRecord, nodeId?: string, title?: string) => {
    const compatibleViewers = artifactViewers(artifact);
    const defaultViewer = compatibleViewers.find((viewer) => viewer.accepts.length > 0) ?? compatibleViewers[0];
    openArtifactViewer(artifact, 'default', defaultViewer?.id ?? null, nodeId, title);
  };

  const showOutputRendererMenu = (key: string) => {
    if (outputHoverTimeoutRef.current !== null) window.clearTimeout(outputHoverTimeoutRef.current);
    setHoveredOutputAnchor(key);
    if (!artifactsLoadedRef.current) void refreshArtifactsRef.current();
    if (client && !anchorInventoryLoaded.current && (loopEditor || workflowStructures.subgraphs?.length || variableOutputs.length)) {
      anchorInventoryLoaded.current = true;
      const request = ++anchorInventoryRequest.current;
      void client.results(project.session_id).then((results) => {
        if (request === anchorInventoryRequest.current) setAnchorInventory(results);
      }).catch(() => { if (request === anchorInventoryRequest.current) anchorInventoryLoaded.current = false; });
    }
  };
  const hideOutputRendererMenu = () => {
    if (outputHoverTimeoutRef.current !== null) window.clearTimeout(outputHoverTimeoutRef.current);
    outputHoverTimeoutRef.current = window.setTimeout(() => setHoveredOutputAnchor(null), 300);
  };
  const historyRef = useRef<CanvasHistoryState>({
    past: [],
    future: [],
    current: '',
  });
  const historyApplyingRef = useRef(false);
  const [historyAvailability, setHistoryAvailability] = useState({ undo: false, redo: false });
  const updateHistoryAvailability = () => {
    const history = historyRef.current;
    setHistoryAvailability({ undo: history.past.length > 0, redo: history.future.length > 0 });
  };
  const appendLog = useCallback((message: string, level: CanvasLogLine['level'] = 'info', timestampMs?: number) => {
    const timestamp = timestampMs ?? Date.now();
    setActivityLog((current) => [
      {
        id: ++logSequenceRef.current,
        timestamp: new Date(timestamp).toLocaleTimeString(),
        message,
        level,
      },
      ...current.slice(0, 4999),
    ]);
  }, []);
  const resetActivityLog = useCallback(() => {
    logSequenceRef.current = 0;
    setActivityLog([]);
  }, []);
  const copyActivityLog = useCallback(async () => {
    if (!navigator.clipboard) return;
    const text = activityLog.map((entry) => `${entry.timestamp} ${entry.message}`).join('\n');
    try {
      await navigator.clipboard.writeText(text);
      setLogCopied(true);
      window.setTimeout(() => setLogCopied(false), 1600);
    } catch {
      setLogCopied(false);
    }
  }, [activityLog]);
  const jumpToLatestActivity = useCallback(() => {
    const feed = activityLogFeedRef.current;
    if (!feed) return;
    feed.scrollTo({ top: 0, behavior: 'auto' });
  }, []);
  const updateActiveWorker = useCallback((worker: RuntimeWorker | null) => {
    activeWorkerRef.current = worker;
    setActiveWorker(worker);
  }, []);
  useEffect(() => {
    return subscribeAppNotifications((notification) => {
      const level: CanvasLogLine['level'] =
        notification.kind === 'error' ? 'error' : notification.kind === 'success' ? 'success' : 'info';
      appendLog(`notification: ${notification.message}`, level);
    });
  }, [appendLog]);
  const setStatus = useCallback(
    (message: string) => {
      const previous = lastStatusRef.current;
      const now = Date.now();
      if (previous?.message === message && now - previous.timestamp < 1000) return;
      lastStatusRef.current = { message, timestamp: now };
      setStatusState(message);
      appendLog(
        message,
        ['failed', 'error', 'invalid', 'could not be loaded'].some((marker) =>
          message.toLowerCase().includes(marker),
        )
          ? 'error'
          : 'info',
      );
    },
    [appendLog],
  );
  const refreshArtifacts = useCallback(
    (force = false) => {
      if (!client || typeof client.currentResults !== 'function') return Promise.resolve<ResultRecord[]>([]);
      if (!force && artifactsLoadedRef.current) return Promise.resolve(currentResultsRef.current);
      if (artifactsRefreshInFlightRef.current) {
        if (force) {
          if (!artifactsRefreshPendingRef.current) {
            let resolve!: (results: ResultRecord[]) => void;
            let reject!: (reason?: unknown) => void;
            const promise = new Promise<ResultRecord[]>((resolvePromise, rejectPromise) => {
              resolve = resolvePromise;
              reject = rejectPromise;
            });
            artifactsRefreshPendingRef.current = { promise, resolve, reject };
          }
          return artifactsRefreshPendingRef.current.promise;
        }
        return artifactsRefreshInFlightRef.current;
      }
      const request = client
        .currentResults(project.session_id)
        .then((artifacts) => {
          ++anchorInventoryRequest.current;
          anchorInventoryLoaded.current = false;
          // Keep the last inventory visible until its replacement arrives.
          setCurrentArtifacts(artifacts);
          currentResultsRef.current = artifacts;
          artifactsLoadedRef.current = true;
          setResultWindows((windows) => {
            let changed = false;
            const updated = windows.map((window) => {
              const latest = latestPublishedResult(window.artifact, artifacts);
              if (!latest || latest.result_id === window.artifact.result_id) return window;
              changed = true;
              return { ...window, artifact: latest };
            });
            return changed ? updated : windows;
          });
          return artifacts;
        })
        .catch(() => []);
      artifactsRefreshInFlightRef.current = request;
      void request.finally(() => {
        if (artifactsRefreshInFlightRef.current !== request) return;
        artifactsRefreshInFlightRef.current = null;
        const pending = artifactsRefreshPendingRef.current;
        if (pending) {
          artifactsRefreshPendingRef.current = null;
          void refreshArtifactsRef.current(true).then(pending.resolve, pending.reject);
        }
      });
      return request;
    },
    [client, project.session_id],
  );
  useEffect(() => {
    refreshArtifactsRef.current = refreshArtifacts;
  }, [refreshArtifacts]);
  useEffect(() => {
    if (!client || !loopEditor) return;
    anchorInventoryLoaded.current = true;
    const request = ++anchorInventoryRequest.current;
    void client.results(project.session_id).then((results) => {
      if (request === anchorInventoryRequest.current) setAnchorInventory(results);
    }).catch(() => { if (request === anchorInventoryRequest.current) anchorInventoryLoaded.current = false; });
  }, [client, project.session_id, loopEditor?.nodeId, loopEditor?.subgraphId, currentResults]);
  useEffect(() => {
    if (!client || !nestedViewerOpen) return;
    let active = true;
    void client.results(project.session_id).then((results) => {
      if (!active) return;
      setAnchorInventory(results);
      anchorInventoryLoaded.current = true;
      setResultWindows((windows) => windows.map((window) => {
        if (!window.artifact.scope_path) return window;
        const latest = results.filter((item) => item.status === 'published' &&
          resultSourceKey(item) === resultSourceKey(window.artifact))
          .sort((a, b) => (b.created_at || '').localeCompare(a.created_at || ''))[0];
        return latest && latest.result_id !== window.artifact.result_id ? { ...window, artifact: latest } : window;
      }));
    }).catch(() => undefined);
    return () => { active = false; };
  }, [client, project.session_id, nestedViewerOpen, currentResults]);

  useEffect(() => {
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== 'Escape') return;
      // The application-level wiki can be opened above the workflow canvas.
      // Let its handler dismiss that top layer before touching canvas state.
      if (document.querySelector('.sf-ontology-wiki-layer')) return;
      if (workspaceWindows?.activeId) return;
      if (functionCreation) {
        event.preventDefault();
        event.stopImmediatePropagation();
        setFunctionCreation(null);
        return;
      }
      if (artifactCleanupNode && !artifactCleanupBusy) {
        event.preventDefault();
        event.stopImmediatePropagation();
        setArtifactCleanupNode(null);
        return;
      }
      if (selectedNodeId || pickerCapabilityId) {
        event.preventDefault();
        event.stopImmediatePropagation();
        setDocumentationFocus(null);
        setSelectedNodeId(null);
        setPickerCapabilityId(null);
        return;
      }
      if (picker) {
        event.preventDefault();
        event.stopImmediatePropagation();
        setPicker(null);
        return;
      }
      setConnection(null);
      pendingConnectionRef.current = null;
    };
    window.addEventListener('keydown', closeOnEscape, true);
    return () => window.removeEventListener('keydown', closeOnEscape, true);
  }, [
    artifactCleanupBusy,
    artifactCleanupNode,
    functionCreation,
    workspaceWindows?.activeId,
    picker,
    pickerCapabilityId,
    selectedNodeId,
  ]);
  const nodeTemplates = useMemo(
    () => {
      const operations = capabilityTemplates(capabilities).filter((template) =>
        !loopEditor || template.kind === 'operation');
      const functions: NodeTemplate[] = (workflowStructures.subgraphs || [])
        .filter((definition) => {
          for (let editor = loopEditor; editor; editor = editor.parent || null)
            if (editor.definition.id === definition.id && editor.definition.version === definition.version) return false;
          return true;
        })
        .map((definition) => ({
          id: `function:${definition.id}@${definition.version}`, kind: 'subgraph_call',
          title: definition.id.replaceAll('_', ' '), description: 'Reusable workflow function.',
          icon: 'fa-solid fa-diagram-project', outputsToCanvas: true, module: 'functions',
          subgraph: { id: definition.id, version: definition.version },
        }));
      return [...operations, ...functions];
    },
    [capabilities, loopEditor, workflowStructures.subgraphs],
  );
  const workflowStructuresForSave = useMemo(() => {
    if (!loopEditor) return workflowStructures;
    const definition = collectForEachBodyDefinition(loopEditor.definition, nodes, edges,
      capabilities, workflowRevision, workflowMetadata, workflowDefinitionRevision, loopEditor.isFunction);
    const updated = [definition];
    for (let parent = loopEditor.parent; parent; parent = parent.parent) updated.push(parent.definition);
    return { subgraphs: [
      ...(workflowStructures.subgraphs || []).filter((item) =>
        !updated.some((entry) => entry.id === item.id && entry.version === item.version)),
      ...updated,
    ] };
  }, [capabilities, edges, loopEditor, nodes, workflowDefinitionRevision, workflowMetadata,
    workflowRevision, workflowStructures]);
  const currentWorkflow = useMemo(
    () => {
      let outer = loopEditor;
      while (outer?.parent) outer = outer.parent;
      return canvasWorkflow(
      outer ? outer.rootNodes : nodes,
      outer?.rootEdges || edges,
      capabilities,
      workflowRevision,
      workflowMetadata,
      workflowDefinitionRevision,
      workflowStructuresForSave,
    ); },
    [capabilities, edges, loopEditor, nodes, workflowDefinitionRevision, workflowMetadata,
      workflowRevision, workflowStructuresForSave],
  );
  const currentWorkflowFingerprint = useMemo(() => workflowFingerprint(currentWorkflow), [currentWorkflow]);
  const unresolvedOperations = useMemo(() => {
    const known = new Set(capabilities.operations.map((operation) => operation.canonical_id));
    const operations = [...currentWorkflow.operations,
      ...(currentWorkflow.subgraphs || []).flatMap((subgraph) => subgraph.operations)];
    return [...new Set(operations.map((operation) => operation.operation).filter((id) => !known.has(id)))];
  }, [capabilities.operations, currentWorkflow]);
  useEffect(() => {
    const definitions = new Map(capabilities.operations.map((operation) => [operation.canonical_id, operation]));
    setNodes((current) => {
      let changed = false;
      const updated = current.map((node) => {
        const definition = node.capabilityId && definitions.get(node.capabilityId);
        if (!definition || (node.title === definition.label && node.description === definition.definition)) return node;
        changed = true;
        return { ...node, title: definition.label, description: definition.definition };
      });
      return changed ? updated : current;
    });
  }, [capabilities.operations]);

  useEffect(() => {
    if (!workflowLoaded) return;
    if (interaction?.type === 'node' || interaction?.type === 'marquee') return;
    const snapshot = { nodes, edges };
    const fingerprint = canvasSnapshotFingerprint(snapshot);
    if (historyApplyingRef.current) {
      historyApplyingRef.current = false;
      historyRef.current.current = fingerprint;
      return;
    }
    if (!historyRef.current.current) {
      historyRef.current.current = fingerprint;
      return;
    }
    if (historyRef.current.current === fingerprint) return;
    historyRef.current = recordCanvasHistory(historyRef.current, snapshot);
    updateHistoryAvailability();
  }, [edges, interaction, nodes, workflowLoaded]);

  const restoreHistorySnapshot = (snapshot: CanvasHistorySnapshot) => {
    historyApplyingRef.current = true;
    setNodes(snapshot.nodes);
    setEdges(snapshot.edges);
  };

  const undoWorkflowEdit = () => {
    const history = historyRef.current;
    const result = undoCanvasHistory(history);
    if (!result) return;
    historyRef.current = result.history;
    updateHistoryAvailability();
    restoreHistorySnapshot(result.snapshot);
    setStatus('Undid the last workflow edit. Save it to persist the change.');
  };

  const redoWorkflowEdit = () => {
    const history = historyRef.current;
    const result = redoCanvasHistory(history);
    if (!result) return;
    historyRef.current = result.history;
    updateHistoryAvailability();
    restoreHistorySnapshot(result.snapshot);
    setStatus('Redid the workflow edit. Save it to persist the change.');
  };

  const workflowDirty =
    workflowLoaded && savedWorkflowFingerprint !== null && currentWorkflowFingerprint !== savedWorkflowFingerprint;
  useEffect(() => {
    currentWorkflowFingerprintRef.current = currentWorkflowFingerprint;
    workflowDirtyRef.current = workflowDirty;
    savingWorkflowRef.current = savingWorkflow;
  }, [currentWorkflowFingerprint, savingWorkflow, workflowDirty]);

  const applyWorkflowEvent = useCallback(
    (event: streamfindEvent) => {
      const projectId =
        typeof event.project === 'string'
          ? event.project
          : event.project &&
              typeof event.project === 'object' &&
              !Array.isArray(event.project) &&
              'session_id' in event.project
            ? String(event.project.session_id)
            : undefined;
      if (projectId && projectId !== project.session_id) return;
      if (
        event.type !== 'workflow.started' &&
        event.execution_id &&
        workflowExecutionIdRef.current &&
        event.execution_id !== workflowExecutionIdRef.current
      )
        return;
      if (event.event_id !== undefined) {
        if (seenEventIdsRef.current.has(event.event_id)) return;
        seenEventIdsRef.current.add(event.event_id);
        if (seenEventIdsRef.current.size > 50000) {
          const first = seenEventIdsRef.current.values().next().value;
          if (first !== undefined) seenEventIdsRef.current.delete(first);
        }
      }
      const payload = event.payload;
      const detail =
        payload && typeof payload === 'object' && !Array.isArray(payload) && 'message' in payload
          ? String(payload.message)
          : undefined;
      const operation = event.operation_id ? ` (${event.operation_id})` : '';
      const payloadLevel =
        payload && typeof payload === 'object' && !Array.isArray(payload) && 'level' in payload
          ? String(payload.level)
          : undefined;
      const workerDetail = (() => {
        const payloadWorker =
          payload && typeof payload === 'object' && !Array.isArray(payload) && 'worker' in payload
            ? payload.worker
            : null;
        const worker =
          payloadWorker && typeof payloadWorker === 'object' && !Array.isArray(payloadWorker)
            ? (payloadWorker as RuntimeWorker)
            : activeWorkerRef.current;
        if (!worker) return '';
        if (payloadWorker && typeof payloadWorker === 'object' && !Array.isArray(payloadWorker))
          updateActiveWorker(worker);
        const id = 'id' in worker ? String(worker.id) : 'unknown';
        const pid = 'process_id' in worker && worker.process_id ? String(worker.process_id) : '—';
        const state = 'state' in worker ? String(worker.state) : 'unknown';
        const job = 'job_id' in worker && worker.job_id ? ` · Job ${String(worker.job_id)}` : '';
        const group =
          'process_group_id' in worker && worker.process_group_id ? ` · Group ${String(worker.process_group_id)}` : '';
        return ` · Worker ${id} · PID ${pid}${group}${job} · ${state}`;
      })();
      if (payload && typeof payload === 'object' && !Array.isArray(payload) && 'worker' in payload) {
        const worker = payload.worker;
        if (
          worker &&
          typeof worker === 'object' &&
          !Array.isArray(worker) &&
          'state' in worker &&
          ['completed', 'failed', 'cancelled'].includes(String(worker.state))
        ) {
          updateActiveWorker(null);
        }
      }
      const level: CanvasLogLine['level'] =
        payloadLevel === 'error' || event.type.endsWith('.failed')
          ? 'error'
          : payloadLevel === 'warning'
            ? 'info'
            : event.type.endsWith('.completed')
              ? 'success'
              : 'info';
      const operationInstance =
          payload &&
          typeof payload === 'object' &&
          !Array.isArray(payload) &&
          'operation_instance' in payload &&
          typeof payload.operation_instance === 'string'
            ? payload.operation_instance
            : undefined;
      if (event.operation_id) {
        const executionState =
          event.type === 'operation.started'
            ? 'running'
            : event.type === 'operation.completed'
              ? 'completed'
              : event.type === 'operation.failed'
                ? 'failed'
                : undefined;
        if (executionState) {
          setNodes((current) =>
            current.map((node) =>
              (
                operationInstance
                  ? node.id === operationInstance
                  : node.id === event.operation_id
              )
                ? { ...node, executionState }
                : node,
            ),
          );
        }
      }
      if (event.type === 'workflow.started') {
        setVariableOutputs([]);
        workflowExecutionIdRef.current = event.execution_id ?? workflowExecutionIdRef.current;
        setNodeOutputResultIds({});
        resetActivityLog();
        setWorkflowState('queued');
      }
      if (event.type === 'operation.completed' && event.operation_id && payload && typeof payload === 'object' &&
        !Array.isArray(payload) && payload.variable_output === true && typeof payload.scope_path === 'string' &&
        payload.output_result_ids && typeof payload.output_result_ids === 'object' && !Array.isArray(payload.output_result_ids)) {
        const path = payload.scope_path;
        const nodeId = path.includes('/node:') ? path.slice(path.lastIndexOf('/node:') + 6) : operationInstance ?? event.operation_id;
        const ids = Object.fromEntries(Object.entries(payload.output_result_ids)
          .filter((entry): entry is [string, string] => typeof entry[1] === 'string'));
        setVariableOutputs((current) => [...current.filter((item) => item.node_id !== nodeId || item.scope_path !== path),
          { node_id: nodeId, scope_path: path, output_result_ids: ids }]);
      }
      if (
        event.operation_id && payload && typeof payload === 'object' && !Array.isArray(payload) &&
        'output_result_ids' in payload && payload.output_result_ids &&
        typeof payload.output_result_ids === 'object' && !Array.isArray(payload.output_result_ids)
      ) {
        const outputResultIds = Object.fromEntries(
          Object.entries(payload.output_result_ids as Record<string, JsonValue>)
            .filter((entry): entry is [string, string] => typeof entry[1] === 'string'),
        );
        const nodeKey = 'loop_node_id' in payload && typeof payload.loop_node_id === 'string' &&
          'local_node_id' in payload && typeof payload.local_node_id === 'string'
          ? `loop:${payload.loop_node_id}:${payload.local_node_id}` :
            ('operation_instance' in payload && typeof payload.operation_instance === 'string'
              ? payload.operation_instance : event.operation_id);
        setNodeOutputResultIds((current) => ({
          ...current,
          [nodeKey]: outputResultIds,
        }));
      }
      if (event.type === 'workflow.definition_changed') {
        const changedWorkflow =
          payload &&
          typeof payload === 'object' &&
          !Array.isArray(payload) &&
          'workflow' in payload &&
          payload.workflow &&
          typeof payload.workflow === 'object' &&
          !Array.isArray(payload.workflow)
            ? (payload.workflow as WorkflowDefinition)
            : null;
        if (changedWorkflow) {
          const changedFingerprint = workflowFingerprint(changedWorkflow);
          const changedMetadata = changedWorkflow.metadata || {};
          const revision = Number(changedWorkflow.metadata.version);
          const localDefinitionMatches =
            changedFingerprint === currentWorkflowFingerprintRef.current &&
            JSON.stringify(changedMetadata) === JSON.stringify(workflowMetadata);
          if (localDefinitionMatches) {
            setWorkflowRevision(revision);
            setWorkflowDefinitionRevision(changedWorkflow.metadata.definition_revision);
            setSavedWorkflowFingerprint(changedFingerprint);
          } else if (workflowDirtyRef.current || savingWorkflowRef.current) {
            setStatus(
              `Workflow changed in another client (revision ${revision}); local edits are preserved. Reload the workflow to view the external changes.`,
            );
          } else {
            setStatus(`Workflow updated by another client (revision ${revision}); refreshing the canvas.`);
            setWorkflowReloadNonce((current) => current + 1);
          }
        }
      }
      appendLog(
        detail ? `${event.type}${operation}: ${detail}${workerDetail}` : `${event.type}${operation}${workerDetail}`,
        level,
        event.timestamp_ms,
      );
      if (
        event.type === 'workflow.completed' ||
        event.type === 'workflow.failed' ||
        event.type === 'workflow.cancelled'
      ) {
        const terminalState =
          event.type === 'workflow.completed' ? 'completed' : event.type === 'workflow.failed' ? 'failed' : 'cancelled';
        setWorkflowState(terminalState);
        setNodes((current) =>
          current.map((node) =>
            node.executionState === 'running'
              ? {
                  ...node,
                  executionState: terminalState === 'cancelled' ? 'idle' : terminalState,
                  executionMessage:
                    terminalState === 'completed'
                      ? undefined
                      : terminalState === 'failed'
                        ? node.executionMessage
                        : 'Workflow cancellation completed.',
                }
              : node,
          ),
        );
        void refreshArtifacts(true);
      }
      if (event.type === 'operation.completed' || event.type === 'operation.failed') {
        // Direct operation calls from MCP or the CLI publish results without
        // producing a workflow terminal event. Refresh immediately so the
        // canvas exposes the new result ports and hover metadata as soon as
        // the service announces completion.
        void refreshArtifacts(true);
      }
    },
    [
      appendLog,
      project.session_id,
      refreshArtifacts,
      resetActivityLog,
      setStatus,
      setWorkflowReloadNonce,
      updateActiveWorker,
      workflowMetadata,
    ],
  );

  useEffect(() => {
    if (!client) return undefined;
    return client.subscribe((event) => {
      const eventKey = JSON.stringify(event);
      const now = Date.now();
      const previousEvent = recentEventRef.current.get(eventKey);
      if (previousEvent && now - previousEvent < 1000) return;
      recentEventRef.current.set(eventKey, now);
      for (const [key, timestamp] of recentEventRef.current)
        if (now - timestamp >= 1000) recentEventRef.current.delete(key);
      applyWorkflowEvent(event);
    });
  }, [applyWorkflowEvent, client]);

  useEffect(() => {
    if (!client || surface === 'workflow') return undefined;
    void refreshArtifacts(true);
    return undefined;
  }, [client, refreshArtifacts, surface]);

  useEffect(() => {
    if (surface !== 'workflow' || !client) return undefined;
    let active = true;
    let refreshedExecution: string | null = null;
    const poll = () =>
      client
        .workflowState(project.session_id)
        .then((result) => {
          if (active) {
            if (result.variable_outputs && !['queued', 'running', 'cancelling'].includes(result.state))
              setVariableOutputs(result.variable_outputs);
            workflowExecutionIdRef.current = result.execution_id ?? null;
            setWorkflowState(result.state);
            updateActiveWorker(result.worker ?? null);
            if (result.progress) setWorkflowProgress(result.progress);
            if (result.state === 'completed' || result.state === 'failed' || result.state === 'cancelled') {
              const execution = `${result.execution_id ?? result.progress?.launch_id ?? ''}:${result.state}`;
              if (refreshedExecution !== execution) {
                refreshedExecution = execution;
                void refreshArtifacts(true);
              }
            } else {
              refreshedExecution = null;
            }
          }
        })
        .catch(() => undefined);
    void poll();
    const timer = window.setInterval(() => void poll(), 1000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, [appendLog, client, project.session_id, refreshArtifacts, surface, updateActiveWorker]);

  useEffect(() => {
    if (surface !== 'workflow' || !client || !workflowLoaded || typeof client.workflowEvents !== 'function')
      return undefined;
    let active = true;
    client
      .workflowState(project.session_id)
      .then(async (state) => {
        if (!active) return;
        workflowExecutionIdRef.current = state.execution_id ?? null;
        setWorkflowState(state.state);
        updateActiveWorker(state.worker ?? null);
        if (state.progress) setWorkflowProgress(state.progress);
        const result = await client.workflowEvents(project.session_id, 0, 20000);
        if (!active) return;
        const latestWorkflowStart = result.events.reduce(
          (latest, event, index) => (event.type === 'workflow.started' ? index : latest),
          -1,
        );
        const events = latestWorkflowStart >= 0 ? result.events.slice(latestWorkflowStart) : result.events;
        for (const event of events) {
          if (!workflowExecutionIdRef.current || event.execution_id === workflowExecutionIdRef.current)
            applyWorkflowEvent(event);
        }
      })
      .catch(() => undefined);
    return () => {
      active = false;
    };
  }, [
    applyWorkflowEvent,
    client,
    project.session_id,
    surface,
    updateActiveWorker,
    workflowLoaded,
  ]);

  useEffect(() => {
    if (surface !== 'workflow') return undefined;
    if (!client || typeof client.workflowDefinition !== 'function') {
      resetActivityLog();
      setLoadedWorkflowKey(workflowLoadKey);
      setStatus('Workflow could not be loaded because the service client is unavailable.');
      return undefined;
    }
    let active = true;
    resetActivityLog();
    appendLog('Loading the saved workflow definition.');
    // The workflow definition and the published-result snapshot are
    // independent reads. Start them together so large result stores do not
    // delay the canvas after the definition has already arrived.
    const artifactRefresh = refreshArtifacts(true);
    client
      .workflowDefinition(project.session_id)
      .then(async (result) => {
        if (!active) return;
        initialViewportFittedRef.current = false;
        setWorkflowRevision(result.workflow.metadata.version);
        setWorkflowDefinitionRevision(result.workflow.metadata.definition_revision);
        if (result.workflow.metadata) set_workflow_metadata(result.workflow.metadata);
        setSavedWorkflowFingerprint(workflowFingerprint(result.workflow));
        const validationDiagnostics = result.diagnostics.map((item) => item.message).filter(Boolean);
        const currentCapabilities = capabilitiesRef.current;
        const hydratedWorkflow = workflowToCanvas(result.workflow, currentCapabilities);
        const loadedNodes = hydratedWorkflow.nodes;
        const savedEdges = hydratedWorkflow.edges;
        setWorkflowStructures(hydratedWorkflow.structures);
        const loadedCapabilities = new Map(
          loadedNodes.map((node) => [
            node.id,
            canvasNodeCapability(node, currentCapabilities.operations),
          ]),
        );
        const loadedEdges = savedEdges.filter((edge) => {
          const sourceCapability = loadedCapabilities.get(edge.source);
          const targetCapability = loadedCapabilities.get(edge.target);
          if (!sourceCapability || !targetCapability) return true;
          const sourcePort = nodePorts(sourceCapability).outputs.find((port) => port.id === edge.sourcePort);
          if (!sourcePort || !targetCapability) return false;
          if (edge.targetPort.startsWith('parameter:')) {
            const parameterName = edge.targetPort.slice('parameter:'.length);
            const parameter = targetCapability.parameters.find((item) => item.name === parameterName);
            return parameter ? portMatchesParameter(sourcePort, parameter) : false;
          }
          const targetPort = nodePorts(targetCapability).inputs.find((port) => port.id === edge.targetPort);
          return targetPort ? portMatchesPort(sourcePort, targetPort) : false;
        });
        const incompatibleSavedConnections = savedEdges.length - loadedEdges.length;
        nextId.current = nextCanvasNodeNumber(loadedNodes);
        setNodes(loadedNodes);
        setEdges(loadedEdges);
        const minimumX = Math.min(0, ...loadedNodes.map((node) => node.x));
        const maximumX = Math.max(NODE_WIDTH, ...loadedNodes.map((node) => node.x + NODE_WIDTH));
        const minimumY = Math.min(0, ...loadedNodes.map((node) => node.y));
        const maximumY = Math.max(NODE_HEIGHT, ...loadedNodes.map((node) => node.y + NODE_HEIGHT));
        setWorldSize((current) => ({
          width: Math.max(current.width, maximumX - minimumX + 800),
          height: Math.max(current.height, maximumY - minimumY + 600),
        }));
        // Output-port availability is derived from the artifact snapshot. Keep the
        // loading overlay visible until that snapshot has arrived so the canvas does
        // not briefly render with every output looking unpublished.
        await artifactRefresh;
        if (!active) return;
        setLoadedWorkflowKey(workflowLoadKey);
        const statusMessages: string[] = [];
        if (!result.valid)
          statusMessages.push(
            `Saved workflow is invalid: ${validationDiagnostics.length ? validationDiagnostics.join('; ') : 'the service returned no diagnostic details.'}`,
          );
        if (incompatibleSavedConnections > 0)
          statusMessages.push(
            `${incompatibleSavedConnections} incompatible or untyped connection(s) were omitted. Reconnect them using matching port types.`,
          );
        if (statusMessages.length === 0)
          statusMessages.push(`Saved workflow loaded: ${loadedNodes.length} node(s), ${loadedEdges.length} connection(s).`);
        setStatus(statusMessages.join(' '));
      })
      .catch((error) => {
        if (active) {
          setLoadedWorkflowKey(workflowLoadKey);
          const detail = error instanceof Error ? error.message : 'Unknown service error.';
          setStatus(`Workflow could not be loaded: ${detail}`);
        }
      });
    return () => {
      active = false;
    };
  }, [
    appendLog,
    client,
    project.session_id,
    refreshArtifacts,
    resetActivityLog,
    setStatus,
    surface,
    workflowLoadKey,
  ]);

  useLayoutEffect(() => {
    const pending = pendingSubgraphViewport.current;
    const canvas = canvasRef.current;
    if (!pending || !canvas) return;
    pendingSubgraphViewport.current = null;
    const viewport = pending === 'fit' && nodes.length
      ? fitCanvasNodes(nodes, (node) => {
        const element = Array.from(canvas.querySelectorAll<HTMLElement>('[data-canvas-node]'))
          .find((candidate) => candidate.dataset.canvasNode === node.id);
        return element?.offsetHeight || NODE_HEIGHT;
      }, canvas.clientWidth, canvas.clientHeight)
      : pending === 'fit' ? { scale: 1, offset: { x: 0, y: 0 } } : pending;
    setScale(viewport.scale);
    setOffset(viewport.offset);
  }, [nodes]);

  useLayoutEffect(() => {
    if (!workflowLoaded || !nodes.length || initialViewportFittedRef.current) return undefined;
    const canvas = canvasRef.current;
    if (!canvas) return undefined;
    const fitted = fitCanvasNodes(nodes, nodeHeight, canvas.clientWidth, canvas.clientHeight);
    initialViewportFittedRef.current = true;
    setScale(fitted.scale);
    setOffset(fitted.offset);
    return undefined;
  }, [nodes, workflowLoaded]);

  const workflowAction = async (action: 'run' | 'cancel') => {
    if (!client) return;
    if (action === 'run' && workflowDirty) {
      setStatus('Save the workflow before running it.');
      return;
    }
    setWorkflowBusy(true);
    try {
      const result =
        action === 'run'
          ? await client.run_workflow(project.session_id)
          : await client.cancelWorkflow(project.session_id);
      if (action === 'run') {
        workflowExecutionIdRef.current = result.execution_id ?? workflowExecutionIdRef.current;
        resetActivityLog();
      }
      setWorkflowState(result.state);
      if (result.progress) setWorkflowProgress(result.progress);
      setStatus(`Workflow ${action} request accepted.`);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : `Workflow ${action} failed.`);
    } finally {
      setWorkflowBusy(false);
    }
  };

  const validateCurrentWorkflow = async (): Promise<boolean> => {
    if (!client) return false;
    setWorkflowBusy(true);
    try {
      const result = await client.validate_workflow(project.session_id, currentWorkflow);
      if (!result.valid) {
        setStatus(`Workflow is invalid: ${result.diagnostics.map((item) => item.message).join('; ')}`);
        setWorkflowState('failed');
        return false;
      }
      setWorkflowState('validated');
      setStatus('Workflow is valid for the current streamfind installation.');
      return true;
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Workflow validation failed.');
      return false;
    } finally {
      setWorkflowBusy(false);
    }
  };

  const discardWorkflowChanges = () => {
    if (!workflowDirty || workflowBusy) return;
    if (!window.confirm('Discard unsaved workflow changes and reload the saved workflow?')) return;
    setStatus('Discarding changes and loading the saved workflow...');
    setWorkflowReloadNonce((value) => value + 1);
  };

  const saveCurrentWorkflow = async (workflowToSave: WorkflowDefinition = currentWorkflow): Promise<boolean> => {
    if (!client || !workflowLoaded) return false;
    if (unresolvedOperations.length) {
      setStatus(`Workflow was not saved. Operation definitions are unavailable: ${unresolvedOperations.join(', ')}.`);
      return false;
    }
    setWorkflowBusy(true);
    setSavingWorkflow(true);
    try {
      const validation = await client.validate_workflow(project.session_id, workflowToSave);
      if (!validation.valid) {
        setStatus(`Workflow was not saved: ${validation.diagnostics.map((item) => item.message).join('; ')}`);
        return false;
      }
      const result = await client.saveWorkflow(project.session_id, workflowToSave);
      setWorkflowRevision(result.workflow.metadata.version);
      setWorkflowDefinitionRevision(result.workflow.metadata.definition_revision);
      setSavedWorkflowFingerprint(workflowFingerprint(result.workflow));

      setStatus(`Workflow saved (revision ${result.workflow.metadata.version}).`);
      return true;
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Workflow could not be saved.');
      return false;
    } finally {
      setSavingWorkflow(false);
      setWorkflowBusy(false);
    }
  };

  const openWorkflowMetadataEditor = () => {
    setMetadataEditorText(JSON.stringify(workflowMetadata, null, 2));
    setMetadataEditorError(null);
    setMetadataEditorOpen(true);
  };

  const saveWorkflowMetadata = async () => {
    try {
      const parsed = JSON.parse(metadataEditorText) as WorkflowMetadata;
      if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed))
        throw new Error('Workflow metadata must be a JSON object.');
      if (client) {
        const validation = await client.validate_workflow(project.session_id, { ...currentWorkflow, metadata: parsed });
        if (!validation.valid) throw new Error(validation.diagnostics.map((item) => item.message).join('; '));
      }
      const saved = await saveCurrentWorkflow({ ...currentWorkflow, metadata: parsed });
      if (!saved) return;
      set_workflow_metadata(parsed);
      setMetadataEditorOpen(false);
      setStatus('Workflow metadata updated and saved.');
    } catch (error) {
      setMetadataEditorError(error instanceof Error ? error.message : 'Metadata JSON is invalid.');
    }
  };

  const clearResultCache = async () => {
    if (!client || workflowBusy) return;
    if (!window.confirm('Clear cached data and cache history? Published results will be retained.')) return;
    setWorkflowBusy(true);
    try {
      await client.clearResultCache(project.session_id);
      historyRef.current = { past: [], current: historyRef.current.current, future: [] };
      updateHistoryAvailability();
      setStatus('Cached data and cache history were cleared; published results were retained.');
      await refreshArtifacts(true);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Cached data could not be cleared.');
    } finally {
      setWorkflowBusy(false);
    }
  };

  const clearAllResults = async () => {
    if (!client || workflowBusy) return;
    if (!window.confirm('Delete all published results and cached data for this project?')) return;
    setWorkflowBusy(true);
    try {
      await client.clearAllResults(project.session_id);
      setStatus('All results and cache entries were cleared; the workflow definition was retained.');
      await refreshArtifacts(true);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Results could not be cleared.');
    } finally {
      setWorkflowBusy(false);
    }
  };

  const resetWorkflow = () => {
    if (workflowBusy) return;
    if (nodes.length && !window.confirm('Reset the workflow to an empty definition? You can undo this edit before saving.')) return;
    nextId.current = 1;
    setNodes([]);
    setEdges([]);
    setWorkflowStructures({ subgraphs: [] });
    setLoopEditor(null);
    setSelectedNodeId(null);
    setSelectedEdgeId(null);
    setWorkflowState('idle');
    setWorkflowProgress({ completed: 0, total: 0, current_step: 0 });
    setStatus('Workflow reset to an empty definition. Save it if desired.');
  };

  const exportWorkflow = () => {
    const blob = new Blob([JSON.stringify(currentWorkflow, null, 2)],
      { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    link.href = url;
    link.download = 'streamfind-workflow.json';
    link.click();
    URL.revokeObjectURL(url);
    setStatus('Workflow exported as streamfind-workflow.json.');
  };

  const applyImportedWorkflow = async (event: ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0];
    event.target.value = '';
    if (!file || !client) return;
    setWorkflowBusy(true);
    try {
      const parsed = JSON.parse(await file.text()) as Partial<WorkflowDefinition>;
      if (parsed.metadata?.schema_version !== 3 || !Array.isArray(parsed.operations) || !Array.isArray(parsed.connections)) {
        throw new Error('The selected file is not a compatible streamfind workflow schema.');
      }
      const imported: WorkflowDefinition = {
        metadata: {
          ...(parsed.metadata || workflowMetadata),
          version: workflowRevision,
          definition_revision: workflowDefinitionRevision,
        } as WorkflowMetadata,
        operations: parsed.operations,
        connections: parsed.connections,
        ...(Array.isArray(parsed.subgraphs) ? { subgraphs: parsed.subgraphs } : {}),
        ...(Array.isArray(parsed.subgraph_calls) ? { subgraph_calls: parsed.subgraph_calls } : {}),
        ...(Array.isArray(parsed.control_connections) ? { control_connections: parsed.control_connections } : {}),
        ...(Array.isArray(parsed.conditional_calls) ? { conditional_calls: parsed.conditional_calls } : {}),
        ...(Array.isArray(parsed.for_each_calls) ? { for_each_calls: parsed.for_each_calls } : {}),
      };
      const validation = await client.validate_workflow(project.session_id, imported);
      if (!validation.valid) {
        setStatus(`Workflow was not loaded: ${validation.diagnostics.map((item) => item.message).join('; ')}`);
        return;
      }
      const { nodes: loadedNodes, edges: loadedEdges, structures } = workflowToCanvas(imported, capabilities);
      nextId.current = nextCanvasNodeNumber(loadedNodes);
      setNodes(loadedNodes);
      setEdges(loadedEdges);
      setWorkflowStructures(structures);
      const minimumX = Math.min(0, ...loadedNodes.map((node) => node.x));
      const maximumX = Math.max(NODE_WIDTH, ...loadedNodes.map((node) => node.x + NODE_WIDTH));
      const minimumY = Math.min(0, ...loadedNodes.map((node) => node.y));
      const maximumY = Math.max(NODE_HEIGHT, ...loadedNodes.map((node) => node.y + NODE_HEIGHT));
      setWorldSize((current) => ({
        width: Math.max(current.width, maximumX - minimumX + 800),
        height: Math.max(current.height, maximumY - minimumY + 600),
      }));
      setWorkflowState('validated');
      setStatus('Workflow imported. Save it to persist it in the project.');
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Workflow could not be imported.');
    } finally {
      setWorkflowBusy(false);
    }
  };

  useEffect(() => {
    if (surface !== 'workflow' || !client || !['queued', 'running', 'cancelling'].includes(workflowState))
      return undefined;
    const timer = window.setInterval(() => {
      client
        .workflowState(project.session_id)
        .then((result) => {
          setWorkflowState(result.state);
          if (result.progress) setWorkflowProgress(result.progress);
        })
        .catch(() => undefined);
    }, 500);
    return () => window.clearInterval(timer);
  }, [client, project.session_id, surface, workflowState]);

  const nodeMap = useMemo(() => new Map(nodes.map((node) => [node.id, node])), [nodes]);
  // The canvas editor keeps the parent nodes when entering a function or loop.
  const anchorContext = useMemo(() => {
    const editors: SubgraphEditor[] = [];
    for (let editor = loopEditor; editor; editor = editor.parent || null) editors.unshift(editor);
    let path = '';
    let iteration: number | undefined;
    let loopPath: string | undefined;
    let keys: string[] | undefined;
    for (const editor of editors) {
      const callNode = editor.rootNodes.find((node) => node.id === editor.nodeId);
      if (!callNode) break;
      path = anchorChildPath(path, editor.nodeId, editor.definition, !editor.isFunction);
      if (!editor.isFunction) {
        loopPath = path;
        keys = callNode.forEachCall?.key_values;
        iteration = anchorIteration[path] ?? 0;
      }
    }
    return { path, iteration, loopPath, keys };
  }, [loopEditor, anchorIteration, anchorInventory]);
  const resolveAnchor = (node: CanvasNode, port: string, scope: AnchorScope = anchorContext) => {
    const definitions = workflowStructures.subgraphs || [];
    if (node.kind === 'subgraph_output') return [];
    if (node.kind === 'subgraph_input' && loopEditor) {
      const parent = loopEditor.parent;
      const scopePath = scope.path.split('/').slice(0, -2).join('/');
      const inputId = port.replace(/^input:/, '');
      // The loop item is selected from the caller's published array.
      if (!loopEditor.isFunction && ['index', 'key'].includes(inputId)) return [];
      const targetPort = loopEditor.isFunction ? `input:${inputId}` : inputId === 'item' ? 'input:items' : `input:${inputId}`;
      const incoming = loopEditor.rootEdges.filter((edge) => edge.target === loopEditor.nodeId && edge.targetPort === targetPort);
      return incoming.flatMap((edge) => {
        const source = loopEditor.rootNodes.find((item) => item.id === edge.source);
        return source ? anchorResults(anchorInventory, { path: scopePath, iteration: parent ? scope.iteration : undefined },
          source, edge.sourcePort, definitions, variableOutputs) : [];
      });
    }
    const inventory = anchorInventory.length ? anchorInventory : currentResults;
    return anchorResults(inventory, scope, node, port, definitions, variableOutputs);
  };
  const inputAnchorResults = (node: CanvasNode, port: string) => edges
    .filter((edge) => edge.target === node.id && edge.targetPort === port)
    .flatMap((edge) => {
      const source = nodeMap.get(edge.source);
      if (!source) return [];
      if (source.kind === 'subgraph_input') return resolveAnchor(source, edge.sourcePort);
      return resolveAnchor(source, edge.sourcePort);
    });
  const renderAnchorResults = (node: CanvasNode, port: NodePort, results: ResultRecord[], key: string) => {
    if (hoveredOutputAnchor !== key) return null;
    const allPublished = results.filter((item) => item.status === 'published');
    const call = key.startsWith('input|') ? undefined : node.forEachCall;
    const loopPath = call ? anchorChildPath(anchorContext.path, node.id,
      { id: call.subgraph_id, version: call.version }, true) : undefined;
    const resultLoopPath = !key.startsWith('input|') && (node.forEachCall || node.subgraphCall)
      ? anchorResultLoopPath(allPublished) : undefined;
    const iterationPath = loopPath || anchorContext.loopPath || resultLoopPath;
    const availableIterations = iterationPath ? anchorIterations(
      anchorInventory.length ? anchorInventory : allPublished, iterationPath) : [];
    // A loop may contain function calls before the runtime iteration segment.
    const resultIterations = resultLoopPath ? anchorIterations(allPublished, resultLoopPath) : [];
    const choices = availableIterations.length ? availableIterations : resultIterations;
    const selectedIteration = iterationPath ? anchorIteration[iterationPath] ??
      (loopPath ? 0 : anchorContext.iteration) ?? 0 : undefined;
    // Resolution already selected the iteration. Variable outputs may reference a
    // result created outside that iteration, so its producer path can differ.
    const published = allPublished;
    const selected = published.find((item) => item.result_id === anchorResultSelection[key]) || published[0];
    if (!allPublished.length && !choices.length) return null;
    return <div className="sf-output-artifact-popover sf-output-renderer-menu is-visible" role="dialog"
      aria-label={`Results for ${port.label}`} onMouseDown={(event) => event.stopPropagation()}
      onMouseEnter={() => showOutputRendererMenu(key)} onMouseLeave={hideOutputRendererMenu}>
      <strong>{port.label}</strong>
      {iterationPath && choices.length > 0 && <label className="sf-anchor-result-field">
        <span className="sf-anchor-field-title">Iteration</span>
        <select value={selectedIteration ?? ''} onChange={(event) => {
          setAnchorIteration((current) => ({ ...current, [iterationPath]: Number(event.target.value) }));
        }}>
          {choices.map((item) => <option key={item.index} value={item.index}>
            {item.index} · {call?.key_values?.[item.index] || anchorContext.keys?.[item.index] || item.key}</option>)}
        </select>
      </label>}
      {published.length > 1 && <label className="sf-anchor-result-field">
        <span className="sf-anchor-field-title">Published result</span>
        <select value={selected.result_id} onChange={(event) => setAnchorResultSelection((current) =>
          ({ ...current, [key]: event.target.value }))}>
          {published.map((item) => <option key={item.result_id} value={item.result_id}>
            {item.created_at || item.result_id}</option>)}
        </select>
      </label>}
      {selected && <div className="sf-anchor-result">
        <span className="sf-output-artifact-id"><code>{displayResultId(selected.result_id)}</code></span>
        <span>{artifactSummary(selected)}</span>
        {artifactViewers(selected).map((viewer) => <button type="button" key={viewer.id}
          onClick={(event) => { event.stopPropagation(); openArtifactViewer(selected, 'default', viewer.id, node.id, port.label); }}>
          {viewer.label}</button>)}
        {isJsonArtifact(selected) && <button type="button" onClick={(event) => {
          event.stopPropagation(); openArtifactViewer(selected, 'default', null, node.id, port.label);
        }}>View JSON</button>}
      </div>}
    </div>;
  };
  const nodeNumbers = useMemo(() => canvasNodeNumbers(nodes, edges), [edges, nodes]);
  const toWorld = (event: ReactMouseEvent): Point => {
    const rect = canvasRef.current?.getBoundingClientRect();
    if (!rect) return { x: 0, y: 0 };
    return { x: (event.clientX - rect.left - offset.x) / scale, y: (event.clientY - rect.top - offset.y) / scale };
  };
  const nodeCapability = (node: CanvasNode) => canvasNodeCapability(node, capabilities.operations);
  const resultLabels = useMemo(() => {
    const labels: Record<string, string> = {};
    for (const result of [...currentResults, ...anchorInventory]) {
      if (result.scope_path && result.node_number) {
        const definition = capabilities.operations.find((item) => item.canonical_id === result.producer_operation);
        const port = nodePorts(definition).outputs.find((item) => item.id === (result.output_port || result.output_port_id));
        if (port) labels[result.result_id] = `${result.node_number} ${port.label}`;
      }
      const node = nodeMap.get(result.producer_instance);
      if (!node) continue;
      const number = nodeNumbers.get(node.id);
      const capability = canvasNodeCapability(node, capabilities.operations);
      const ports = nodePorts(capability).outputs;
      const portId = result.output_port ?? result.output_port_id;
      const port = portId
        ? ports.find((candidate) => candidate.id === portId)
        : ports.find((candidate) => artifactContractMatches(result.contract_id, candidate.semanticContract));
      if (number === undefined || !port) continue;
      const presentation = outputPortPresentation(capability, port, node.parameters || {});
      labels[result.result_id] = `${number} ${presentation.label}`;
    }
    return labels;
  }, [currentResults, anchorInventory, nodeMap, nodeNumbers, capabilities.operations]);
  const viewerResults = useMemo(() => {
    if (!anchorInventory.length) return currentResults;
    const latest = new Map<string, ResultRecord>();
    for (const result of [...currentResults, ...anchorInventory]) {
      if (result.status !== 'published') continue;
      const key = resultSourceKey(result);
      const previous = latest.get(key);
      if (!previous || (result.created_at || '') > (previous.created_at || '')) latest.set(key, result);
    }
    return [...latest.values()];
  }, [currentResults, anchorInventory]);
  const connectedInputPresentation = (
    targetNode: CanvasNode,
    targetCapability: ReturnType<typeof nodeCapability>,
    targetPort: NodePort,
  ) => {
    const incoming = edges.filter((edge) => edge.target === targetNode.id && edge.targetPort === targetPort.id);
    const [edge] = incoming;
    if (incoming.length !== 1 || !edge) return targetPort;
    const sourceNode = nodeMap.get(edge.source);
    if (!sourceNode) return targetPort;
    const sourceCapability = nodeCapability(sourceNode);
    const sourcePort = nodePorts(sourceCapability).outputs.find((port) => port.id === edge.sourcePort);
    if (!sourcePort) return targetPort;
    return connectedInputPortPresentation(
      targetCapability,
      targetPort,
      outputPortPresentation(sourceCapability, sourcePort, sourceNode.parameters || {}),
    );
  };
  const parametersExpanded = (node: CanvasNode) => parameterSectionExpanded(node, capabilities);
  // This layout helper intentionally tracks the latest measured anchor positions.
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const positionedPort = (node: CanvasNode, portId: string, direction: 'input' | 'output'): Point =>
    portPosition(
      node,
      nodeCapability(node),
      portId,
      direction,
      anchorCenters[`${node.id}|${direction}|${portId}`],
      parametersExpanded(node),
    );
  const typedPort = (node: CanvasNode, portId: string, direction: 'input' | 'output'): string =>
    edgeTypeKey(nodeCapability(node), portId, direction);

  useEffect(() => {
    const frame = window.requestAnimationFrame(() => {
      const canvas = canvasRef.current;
      if (!canvas) return;
      const canvasRect = canvas.getBoundingClientRect();
      const next: Record<string, Point> = {};
      document.querySelectorAll<HTMLElement>('[data-canvas-anchor]').forEach((element) => {
        const key = element.dataset.canvasAnchor;
        if (!key) return;
        const rect = element.getBoundingClientRect();
        next[key] = {
          x: (rect.left + rect.width / 2 - canvasRect.left - offset.x) / scale,
          y: (rect.top + rect.height / 2 - canvasRect.top - offset.y) / scale,
        };
      });
      document.querySelectorAll<HTMLElement>('[data-canvas-parameter-summary]').forEach((element) => {
        const nodeId = element.dataset.canvasParameterSummary;
        const node = nodeId ? nodeMap.get(nodeId) : undefined;
        const capability = node?.capabilityId
          ? capabilities.operations.find((item) => item.canonical_id === node.capabilityId)
          : undefined;
        if (!node || !capability) return;
        const rect = element.getBoundingClientRect();
        const point = {
          x: (rect.left + rect.width / 2 - canvasRect.left - offset.x) / scale,
          y: (rect.top + rect.height / 2 - canvasRect.top - offset.y) / scale,
        };
        capability.parameters.forEach((parameter) => {
          next[`${node.id}|input|parameter:${parameter.name}`] = point;
        });
      });
      const previous = anchorCentersRef.current;
      const keys = Object.keys(next);
      const unchanged =
        keys.length === Object.keys(previous).length &&
        keys.every((key) => previous[key]?.x === next[key].x && previous[key]?.y === next[key].y);
      if (!unchanged) {
        anchorCentersRef.current = next;
        setAnchorCenters(next);
      }
    });
    return () => window.cancelAnimationFrame(frame);
  }, [capabilities.operations, nodeMap, nodes, offset, scale]);

  useEffect(() => {
    const move = (event: globalThis.MouseEvent) => {
      if (interaction?.type === 'pan') {
        setOffset({ x: event.clientX - (interaction.originX || 0), y: event.clientY - (interaction.originY || 0) });
        return;
      }
      const rightDrag = rightDragRef.current;
      if (rightDrag && !rightDrag.moved) {
        const movedX = event.clientX - rightDrag.start.x;
        const movedY = event.clientY - rightDrag.start.y;
        if (Math.hypot(movedX, movedY) >= 4) {
          rightDrag.moved = true;
          suppressContextMenuRef.current = true;
          const start = rightDrag.start;
          setInteraction({ type: 'marquee', startX: start.x, startY: start.y });
        }
      }
      if (rightDragRef.current?.moved) {
        const rect = canvasRef.current?.getBoundingClientRect();
        if (rect) {
          const start = rightDragRef.current.start;
          const current = {
            x: (event.clientX - rect.left - offset.x) / scale,
            y: (event.clientY - rect.top - offset.y) / scale,
          };
          const x = Math.min(start.x, current.x);
          const y = Math.min(start.y, current.y);
          const width = Math.abs(current.x - start.x);
          const height = Math.abs(current.y - start.y);
          setSelectionBox({ x, y, width, height });
          setSelectedNodeIds(
            nodesRef.current
              .filter(
                (node) =>
                  node.x < x + width && node.x + NODE_WIDTH > x && node.y < y + height && node.y + NODE_HEIGHT > y,
              )
              .map((node) => node.id),
          );
        }
      }
      if (interaction?.type === 'node' && interaction.id) {
        const draggedNodeId = interaction.id;
        dragPointerRef.current = { clientX: event.clientX, clientY: event.clientY };
        if (dragFrameRef.current === null) {
          dragFrameRef.current = window.requestAnimationFrame(() => {
            dragFrameRef.current = null;
            const pointer = dragPointerRef.current;
            if (!pointer) return;
            const rect = canvasRef.current?.getBoundingClientRect();
            if (!rect) return;
            let x = (pointer.clientX - rect.left - offset.x) / scale - (interaction.offsetX || 0);
            let y = (pointer.clientY - rect.top - offset.y) / scale - (interaction.offsetY || 0);
            if (gridVisible) {
              x = Math.round(x / GRID_SIZE) * GRID_SIZE;
              y = Math.round(y / GRID_SIZE) * GRID_SIZE;
            }
            const draggedOrigin = interaction.origins?.[draggedNodeId] ?? { x, y };
            const deltaX = x - draggedOrigin.x;
            const deltaY = y - draggedOrigin.y;
            const selectedOrigins = Object.values(interaction.origins || {});
            const minimumX = selectedOrigins.length
              ? Math.min(...selectedOrigins.map((origin) => origin.x + deltaX))
              : x;
            const minimumY = selectedOrigins.length
              ? Math.min(...selectedOrigins.map((origin) => origin.y + deltaY))
              : y;
            // Grow the canvas when a drag reaches an edge.  For the top/left
            // edges, moving the world origin creates visible space in that
            // direction; the node remains under the pointer and is not
            // clamped at the old boundary.
            const edgeMargin = 240;
            const minimumNodeX = selectedOrigins.length ? minimumX : x;
            const minimumNodeY = selectedOrigins.length ? minimumY : y;
            const proposedMaximumX = selectedOrigins.length
              ? Math.max(...selectedOrigins.map((origin) => origin.x + deltaX + NODE_WIDTH))
              : x + NODE_WIDTH;
            const proposedMaximumY = selectedOrigins.length
              ? Math.max(...selectedOrigins.map((origin) => origin.y + deltaY + NODE_HEIGHT))
              : y + NODE_HEIGHT;
            const currentWorld = worldSizeRef.current;
            const edges = {
              left: minimumNodeX < edgeMargin,
              right: proposedMaximumX > currentWorld.width - edgeMargin,
              top: minimumNodeY < edgeMargin,
              bottom: proposedMaximumY > currentWorld.height - edgeMargin,
            };
            // Keep an expansion allocated to an edge. It is re-armed only
            // after the dragged group has moved well clear of that edge;
            // releasing and grabbing the same node must not grow/jump again.
            const resetMargin = edgeMargin * 2;
            if (minimumNodeX > resetMargin) dragExpandedEdgesRef.current.left = false;
            if (proposedMaximumX < currentWorld.width - resetMargin) dragExpandedEdgesRef.current.right = false;
            if (minimumNodeY > resetMargin) dragExpandedEdgesRef.current.top = false;
            if (proposedMaximumY < currentWorld.height - resetMargin) dragExpandedEdgesRef.current.bottom = false;
            const growWidth =
              (edges.left && !dragExpandedEdgesRef.current.left) ||
              (edges.right && !dragExpandedEdgesRef.current.right);
            const growHeight =
              (edges.top && !dragExpandedEdgesRef.current.top) ||
              (edges.bottom && !dragExpandedEdgesRef.current.bottom);
            if (edges.left) dragExpandedEdgesRef.current.left = true;
            if (edges.right) dragExpandedEdgesRef.current.right = true;
            if (edges.top) dragExpandedEdgesRef.current.top = true;
            if (edges.bottom) dragExpandedEdgesRef.current.bottom = true;
            const rightGrowth = growWidth ? Math.ceil((currentWorld.width * 0.3) / GRID_SIZE) * GRID_SIZE : 0;
            const bottomGrowth = growHeight ? Math.ceil((currentWorld.height * 0.3) / GRID_SIZE) * GRID_SIZE : 0;
            const nextWorld = {
              width: currentWorld.width + rightGrowth,
              height: currentWorld.height + bottomGrowth,
            };
            if (rightGrowth || bottomGrowth) {
              worldSizeRef.current = nextWorld;
              setWorldSize(nextWorld);
            }
            // The world grows by 30%, but only a small amount of that new
            // space needs to be revealed immediately.  Moving by the full
            // growth amount makes the whole workflow jump far away from the
            // pointer and produces very long connector segments.
            const edgeRevealDistance = 240;
            if (edges.left && growWidth) {
              setOffset((current) => ({ ...current, x: current.x + edgeRevealDistance * scale }));
            }
            if (edges.top && growHeight) {
              setOffset((current) => ({ ...current, y: current.y + edgeRevealDistance * scale }));
            }
            setNodes((current) =>
              current.map((node) => {
                const origin = interaction.origins?.[node.id];
                if (!origin) return node.id === draggedNodeId ? { ...node, x, y } : node;
                return {
                  ...node,
                  x: origin.x + deltaX,
                  y: origin.y + deltaY,
                };
              }),
            );
          });
        }
      }
      const pendingConnection = pendingConnectionRef.current;
      if (!connection && pendingConnection) {
        const movedX = event.clientX - pendingConnection.startX;
        const movedY = event.clientY - pendingConnection.startY;
        if (Math.hypot(movedX, movedY) >= 4) {
          const source = nodeMap.get(pendingConnection.source);
          if (source) {
            pendingConnectionRef.current = null;
            setConnection({
              source: pendingConnection.source,
              sourcePort: pendingConnection.sourcePort,
              point: positionedPort(source, pendingConnection.sourcePort, 'output'),
            });
            setStatus('Drag this output to a compatible input on another operation.');
          }
        }
      }
      if (connection) {
        const rect = canvasRef.current?.getBoundingClientRect();
        if (rect)
          setConnection({
            ...connection,
            point: {
              x: (event.clientX - rect.left - offset.x) / scale,
              y: (event.clientY - rect.top - offset.y) / scale,
            },
          });
      }
    };
    const up = () => {
      if (rightDragRef.current?.moved) setSelectionBox(null);
      pendingConnectionRef.current = null;
      setInteraction(null);
      rightDragRef.current = null;
    };
    const blur = () => {
      if (dragFrameRef.current !== null) window.cancelAnimationFrame(dragFrameRef.current);
      dragFrameRef.current = null;
      rightDragRef.current = null;
      setSelectionBox(null);
      setInteraction(null);
      setConnection(null);
    };
    window.addEventListener('mousemove', move);
    window.addEventListener('mouseup', up);
    window.addEventListener('blur', blur);
    return () => {
      window.removeEventListener('mousemove', move);
      window.removeEventListener('mouseup', up);
      window.removeEventListener('blur', blur);
    };
  }, [connection, gridVisible, interaction, nodeMap, offset, positionedPort, scale, setStatus]);

  useEffect(() => {
    const centerProject = () => {
      const canvas = canvasRef.current;
      const entry = nodes[0];
      if (!canvas || !entry) return;
      setOffset({
        x: canvas.clientWidth / 2 - (entry.x + NODE_WIDTH / 2) * scale,
        y: canvas.clientHeight / 2 - (entry.y + NODE_HEIGHT / 2) * scale,
      });
    };
    const frame = window.requestAnimationFrame(centerProject);
    return () => window.cancelAnimationFrame(frame);
    // The initial project node is centered once; dragging must not recenter the canvas.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return undefined;
    const handleWheel = (event: WheelEvent) => {
      if (
        (event.target as HTMLElement).closest(
          '.sf-canvas-toolbar, .sf-canvas-picker, .sf-canvas-status, .sf-node-info-pane, .sf-json-editor-overlay, .sf-artifact-viewer-backdrop',
        )
      )
        return;
      event.preventDefault();
      if (!event.ctrlKey && !event.metaKey) {
        setOffset((current) => ({ x: current.x - event.deltaX, y: current.y - event.deltaY }));
        return;
      }
      const rect = canvas.getBoundingClientRect();
      const cursorX = event.clientX - rect.left;
      const cursorY = event.clientY - rect.top;
      const { offset: currentOffset, scale: currentScale } = viewportRef.current;
      const worldX = (cursorX - currentOffset.x) / currentScale;
      const worldY = (cursorY - currentOffset.y) / currentScale;
      const nextScale = Math.min(2.8, Math.max(MIN_CANVAS_SCALE, currentScale * Math.exp(-event.deltaY * 0.0015)));
      setScale(nextScale);
      setOffset({ x: cursorX - worldX * nextScale, y: cursorY - worldY * nextScale });
    };
    canvas.addEventListener('wheel', handleWheel, { passive: false });
    return () => canvas.removeEventListener('wheel', handleWheel);
  }, []);

  const beginPan = (event: ReactMouseEvent) => {
    const target = event.target as HTMLElement;
    if (target.closest('.sf-canvas-node, .sf-canvas-toolbar, .sf-canvas-picker')) return;
    if (event.button === 2) {
      rightDragRef.current = { start: toWorld(event), moved: false };
      setSelectionBox(null);
      return;
    }
    if (event.button !== 0 && event.button !== 1) return;
    setSelectedNodeIds([]);
    setSelectedEdgeId(null);
    setSelectedNodeId(null);
    setDocumentationFocus(null);
    setPicker(null);
    setInteraction({ type: 'pan', originX: event.clientX - offset.x, originY: event.clientY - offset.y });
  };
  const beginRightSelection = (event: ReactMouseEvent) => {
    event.stopPropagation();
    if (event.button !== 2) return;
    rightDragRef.current = { start: toWorld(event), moved: false };
    setSelectionBox(null);
  };
  const openFunctionCreation = (mode: 'empty' | 'selection') => {
    setFunctionIdentifier('my_function');
    setFunctionCreationError(null);
    setFunctionCreation(mode);
  };
  const submitFunctionCreation = () => {
    const name = functionIdentifier.trim();
    if (!/^[A-Za-z][A-Za-z0-9_]*$/.test(name) ||
        workflowStructures.subgraphs?.some((definition) => definition.id === name)) {
      setFunctionCreationError('Choose a unique identifier using letters, numbers and underscores, starting with a letter.');
      return;
    }
    if (functionCreation === 'empty') {
      createEmptyFunction(name);
      setFunctionCreation(null);
      return;
    }
    if (functionCreation !== 'selection') return;
    try {
      const result = extractWorkflowFunction(nodes, edges, selectedNodeIds, name,
        String(nextId.current), capabilities);
      nextId.current++;
      setWorkflowStructures((current) => ({ subgraphs: [...(current.subgraphs || []), result.definition] }));
      setNodes(result.nodes);
      setEdges(result.edges);
      setSelectedNodeIds([]);
      setSelectedNodeId(null);
      setFunctionCreation(null);
      setStatus(`Created workflow function ${name}. Save the workflow to persist it.`);
    } catch (error) {
      setFunctionCreationError(error instanceof Error ? error.message : 'Could not create workflow function.');
    }
  };
  const createEmptyFunction = (id: string) => {
    const definition: WorkflowSubgraphDefinition = { id, version: 1, inputs: [], outputs: [], operations: [], connections: [] };
    const callId = String(nextId.current++);
    const call: CanvasNode = { id: callId, kind: 'subgraph_call', title: id.replaceAll('_', ' '),
      description: 'Reusable workflow function.', x: picker?.x || 100, y: picker?.y || 100, outputsToCanvas: true,
      subgraphCall: { id: Number(callId), subgraph_id: id, version: 1 }, dynamicPorts: subgraphNodePorts(definition) };
    setWorkflowStructures((current) => ({ subgraphs: [...(current.subgraphs || []), definition] }));
    setNodes((current) => [...current, call]);
    setPicker(null);
    setStatus(`Created ${id}. Open its body to add operations and interface ports.`);
  };
  const applyFunctionInterface = () => {
    if (!loopEditor?.isFunction || functionInterfaceText === null) return;
    try {
      const parsed = JSON.parse(functionInterfaceText) as { inputs: typeof loopEditor.definition.inputs; outputs: typeof loopEditor.definition.outputs };
      if (!Array.isArray(parsed.inputs) || !Array.isArray(parsed.outputs)) throw new Error('Provide inputs and outputs arrays.');
      for (const ports of [parsed.inputs, parsed.outputs]) {
        const ids = new Set<string>();
        for (const port of ports) {
          if (!port.id || ids.has(port.id) || !port.schema?.type) throw new Error('Each port needs a unique id and a schema type.');
          ids.add(port.id);
        }
      }
      const definition = { ...loopEditor.definition, inputs: parsed.inputs, outputs: parsed.outputs };
      setLoopEditor({ ...loopEditor, definition });
      setEdges((current) => [
        ...current.filter((edge) => edge.source !== LOOP_INPUT_NODE_ID && edge.target !== LOOP_OUTPUT_NODE_ID),
        ...parsed.inputs.flatMap((port) => (port.targets || []).map((target) => ({
          id: `input-${port.id}-${target.operation_id}-${target.target_port}`, source: LOOP_INPUT_NODE_ID,
          sourcePort: port.id, target: String(target.operation_id), targetPort: target.target_port,
        }))),
        ...parsed.outputs.filter((port) => port.source_operation && port.source_port).map((port) => ({
          id: `output-${port.id}`, source: String(port.source_operation), sourcePort: port.source_port,
          target: LOOP_OUTPUT_NODE_ID, targetPort: port.id,
        })),
      ]);
      setNodes((current) => current.map((node) => {
        if (node.id === LOOP_INPUT_NODE_ID) return { ...node, dynamicPorts: { inputs: [], outputs: parsed.inputs.map((port) =>
          ({ id: port.id, label: port.pref_label || port.id, description: port.definition, direction: 'output' as const, schema: port.schema })) } };
        if (node.id === LOOP_OUTPUT_NODE_ID) return { ...node, dynamicPorts: { outputs: [], inputs: parsed.outputs.map((port) =>
          ({ id: port.id, label: port.pref_label || port.id, description: port.definition, direction: 'input' as const, schema: port.schema })) } };
        return node;
      }));
      setFunctionInterfaceText(null);
      setFunctionInterfaceError(null);
      setStatus('Function interface updated. Return to the parent to update its calls.');
    } catch (error) { setFunctionInterfaceError(error instanceof Error ? error.message : 'Invalid interface.'); }
  };
  const exportSelectedFunction = () => {
    const node = selectedFunctionNode;
    const call = node?.subgraphCall || (loopEditor?.isFunction
      ? { subgraph_id: loopEditor.definition.id, version: loopEditor.definition.version } : undefined);
    if (!call) return;
    try {
      const definitions = workflowStructuresForSave.subgraphs || [];
      const bundle = exportWorkflowFunction(call, definitions);
      const url = URL.createObjectURL(new Blob([JSON.stringify(bundle, null, 2)], { type: 'application/json' }));
      const link = document.createElement('a'); link.href = url; link.download = `${call.subgraph_id}.function.json`;
      link.click(); URL.revokeObjectURL(url);
    } catch (error) { setStatus(error instanceof Error ? error.message : 'Function export failed.'); }
  };
  const forkSelectedFunction = () => {
    const node = selectedFunctionNode;
    const call = node?.subgraphCall;
    if (!node || !call) return;
    const definitions = workflowStructures.subgraphs || [];
    const source = definitions.find((item) => item.id === call.subgraph_id && item.version === call.version);
    if (!source) return;
    const version = Math.max(...definitions.filter((item) => item.id === source.id).map((item) => item.version)) + 1;
    const copy = { ...structuredClone(source), version };
    setWorkflowStructures({ subgraphs: [...definitions, copy] });
    setNodes((current) => current.map((item) => item.id === node.id
      ? { ...item, subgraphCall: { ...call, version }, dynamicPorts: subgraphNodePorts(copy) } : item));
    setStatus(`Created ${source.id} version ${version} for this call. Other calls retain their pinned versions.`);
  };
  const importFunction = async (event: ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0]; event.target.value = '';
    if (!file) return;
    try {
      const { entry, definitions } = importWorkflowFunction(JSON.parse(await file.text()), workflowStructures.subgraphs || []);
      const definition = definitions.find((item) => item.id === entry.subgraph_id && item.version === entry.version)!;
      const id = String(nextId.current++);
      const call: CanvasNode = { id, kind: 'subgraph_call', title: definition.id.replaceAll('_', ' '),
        description: 'Reusable workflow function.', x: picker?.x || 100, y: picker?.y || 100, outputsToCanvas: true,
        subgraphCall: { id: Number(id), ...entry }, dynamicPorts: subgraphNodePorts(definition) };
      setWorkflowStructures({ subgraphs: definitions });
      setNodes((current) => [...current, call]); setPicker(null);
      setStatus(`Imported ${definition.id}. Validate and save the workflow to persist it.`);
    } catch (error) { setStatus(error instanceof Error ? error.message : 'Function import failed.'); }
  };
  const beginNodeDrag = (event: ReactMouseEvent, node: CanvasNode) => {
    event.stopPropagation();
    if (event.button === 2) {
      beginRightSelection(event);
      return;
    }
    const point = toWorld(event);
    setPicker(null);
    const selectedIds = selectedNodeIds.includes(node.id) ? selectedNodeIds : [node.id];
    const origins = Object.fromEntries(
      nodes
        .filter((candidate) => selectedIds.includes(candidate.id))
        .map((candidate) => [candidate.id, { x: candidate.x, y: candidate.y }]),
    );
    setSelectedNodeIds(selectedIds);
    setInteraction({
      type: 'node',
      id: node.id,
      selectedIds,
      origins,
      offsetX: point.x - node.x,
      offsetY: point.y - node.y,
    });
  };
  const beginConnection = (event: ReactMouseEvent, node: CanvasNode, sourcePort: string) => {
    event.stopPropagation();
    setPicker(null);
    setConnection(null);
    pendingConnectionRef.current = { source: node.id, sourcePort, startX: event.clientX, startY: event.clientY };
  };
  const updateForEachItemSchema = (node: CanvasNode, schema: JsonSchema) => {
    if (node.kind !== 'for_each' || !node.forEachCall) return;
    const definition = (workflowStructures.subgraphs || []).find((item) =>
      item.id === node.forEachCall?.subgraph_id && item.version === node.forEachCall?.version);
    if (!definition) return;
    const updated = { ...definition, inputs: definition.inputs.map((input) =>
      input.id === 'item' ? { ...input, schema } : input) };
    setWorkflowStructures((current) => ({ subgraphs: (current.subgraphs || []).map((item) =>
      item.id === updated.id && item.version === updated.version ? updated : item) }));
    setNodes((current) => current.map((candidate) => candidate.id === node.id
      ? { ...candidate, dynamicPorts: forEachNodePorts(updated, capabilities) } : candidate));
  };
  const canConnect = (source: CanvasNode, target: CanvasNode, targetPort: string, sourcePortId: string): boolean => {
    const sourcePorts = nodePorts(nodeCapability(source)).outputs;
    const targetPorts = nodePorts(nodeCapability(target)).inputs;
    const targetCapability = nodeCapability(target);
    const parameterName = targetPort.startsWith('parameter:') ? targetPort.slice('parameter:'.length) : '';
    const sourcePort = sourcePorts.find((port) => port.id === sourcePortId);
    const targetInput = targetPorts.find((port) => port.id === targetPort);
    if (sourcePort?.schema?.type === 'execution' || targetInput?.schema?.type === 'execution')
      return sourcePort !== undefined && targetInput !== undefined &&
        portMatchesPort(sourcePort, targetInput);
    if (target.kind === 'for_each' && targetPort === 'input:items')
      return sourcePort?.schema?.type === 'array' ||
        (Array.isArray(sourcePort?.schema?.type) && sourcePort.schema.type.includes('array'));
    if (loopEditor && target.kind === 'subgraph_output' && sourcePort?.schema)
      return !loopEditor.isFunction || !!(targetInput && portMatchesPort(sourcePort, targetInput));
    const targetParameter = targetCapability?.parameters.find((parameter) => parameter.name === parameterName);
    const compatibleTypes = sourcePort && targetInput ? portMatchesPort(sourcePort, targetInput) : false;
    const parameterCompatible =
      sourcePort && targetParameter ? portMatchesParameter(sourcePort, targetParameter) : false;
    return sourcePort !== undefined && (compatibleTypes || parameterCompatible);
  };
  const finishConnection = (event: ReactMouseEvent, target: CanvasNode, targetPort: string) => {
    event.stopPropagation();
    const activeConnection = connectionRef.current;
    if (!activeConnection || activeConnection.source === target.id) return;
    const source = nodeMap.get(activeConnection.source);
    if (!source || !canConnect(source, target, targetPort, activeConnection.sourcePort)) {
      setConnection(null);
      setStatus('Connect a typed output to an input that accepts its type. For each Items accepts arrays.');
      return;
    }
    const sourcePort = nodePorts(nodeCapability(source)).outputs.find(
      (port) => port.id === activeConnection.sourcePort,
    );
    const edgeId = `${activeConnection.source}-${activeConnection.sourcePort}-${target.id}-${targetPort}`;
    const controlEdge = sourcePort?.schema?.type === 'execution';
    setEdges((current) => {
      if (controlEdge)
        current = current.filter((edge) => edge.target !== target.id || edge.kind !== 'control');
      const currentConnections = (target.kind === 'for_each' && targetPort === 'input:items') ||
        (target.kind === 'if' && targetPort === 'input:condition')
        ? current.filter((edge) => edge.target !== target.id || edge.targetPort !== targetPort)
        : current;
      return currentConnections.some((edge) => edge.id === edgeId)
        ? currentConnections
        : [...currentConnections, {
            id: edgeId,
            source: activeConnection.source,
            sourcePort: activeConnection.sourcePort,
            target: target.id,
            targetPort,
            ...(controlEdge ? { kind: 'control' as const } : {}),
          }];
    });
    if (loopEditor && target.kind === 'subgraph_output' && sourcePort?.schema) {
      const presentation = outputPortPresentation(
        nodeCapability(source!), sourcePort, source!.parameters || {},
      );
      const definition = { ...loopEditor.definition, outputs: loopEditor.definition.outputs.map((output) =>
        output.id === targetPort ? {
          ...output,
          schema: loopEditor.isFunction ? output.schema : sourcePort.schema!,
          pref_label: loopEditor.isFunction ? output.pref_label : presentation.label,
          definition: loopEditor.isFunction ? output.definition : presentation.description || '',
        } : output) };
      syncLoopOutputDefinition(definition);
    }
    if (!loopEditor && target.kind === 'for_each' && targetPort === 'input:items' && target.forEachCall)
      updateForEachItemSchema(target, sourcePort?.schema?.items || { type: 'json' });
    setConnection(null);
    setPicker(null);
    setStatus('Connected workflow nodes.');
  };
  const syncLoopOutputDefinition = (definition: WorkflowSubgraphDefinition) => {
    setLoopEditor((current) => current ? { ...current, definition } : current);
    const inputs = (loopEditor?.isFunction ? subgraphNodePorts(definition) :
      forEachNodePorts(definition, capabilities)).outputs.map((output) => ({
      ...output,
      id: output.id.slice('output:'.length),
      direction: 'input' as const,
      required: true,
    }));
    setNodes((current) => current.map((node) => node.id === LOOP_OUTPUT_NODE_ID
      ? { ...node, dynamicPorts: { inputs, outputs: [] } }
      : node));
  };
  const removeLoopOutputsForConnections = (edgesToRemove: CanvasEdge[]) => {
    if (!loopEditor) return;
    const removedPorts = new Set(edgesToRemove
      .filter((edge) => edge.target === LOOP_OUTPUT_NODE_ID)
      .map((edge) => edge.targetPort));
    if (!removedPorts.size || !loopEditor.definition.outputs.some((output) => removedPorts.has(output.id))) return;
    syncLoopOutputDefinition({
      ...loopEditor.definition,
      outputs: loopEditor.definition.outputs.filter((output) => !removedPorts.has(output.id)),
    });
  };
  const addForEachInputFromConnection = (node: CanvasNode) => {
    const activeConnection = connectionRef.current;
    if (node.kind !== 'for_each' || !node.forEachCall || !activeConnection) return;
    const source = nodeMap.get(activeConnection.source);
    const sourcePort = source && nodePorts(nodeCapability(source)).outputs.find(
      (port) => port.id === activeConnection.sourcePort,
    );
    if (!source || source.id === node.id || !sourcePort?.schema?.type) {
      setConnection(null);
      setStatus('For each captures require a typed output from another node.');
      return;
    }
    const existing = (workflowStructures.subgraphs || []).find((definition) =>
      definition.id === node.forEachCall?.subgraph_id && definition.version === node.forEachCall?.version);
    const itemSchema = node.dynamicPorts?.inputs.find((port) => port.id === 'input:items')?.schema?.items ||
      { type: 'json' };
    const definition: WorkflowSubgraphDefinition = existing || {
      id: node.forEachCall.subgraph_id,
      version: node.forEachCall.version,
      inputs: [{ id: 'item', schema: itemSchema, targets: [] }],
      outputs: [], operations: [], connections: [],
    };
    const inputId = forEachCaptureInputId(definition.inputs);
    const presentation = outputPortPresentation(
      nodeCapability(source), sourcePort, source.parameters || {},
    );
    const prefLabel = captureLabel(presentation.label, inputId);
    const definitionText = presentation.description || sourcePort.schema.description || '';
    const updated = { ...definition, inputs: [...definition.inputs, {
      id: inputId,
      pref_label: prefLabel,
      ...(definitionText ? { definition: definitionText } : {}),
      schema: { ...sourcePort.schema },
      targets: [],
    }] };
    const targetPort = `input:${inputId}`;
    const edgeId = `${source.id}-${sourcePort.id}-${node.id}-${targetPort}`;
    setWorkflowStructures((current) => ({ subgraphs: [
      ...(current.subgraphs || []).filter((item) => item.id !== updated.id || item.version !== updated.version),
      updated,
    ] }));
    setNodes((current) => current.map((candidate) => candidate.id === node.id
      ? { ...candidate, dynamicPorts: forEachNodePorts(updated, capabilities) } : candidate));
    setEdges((current) => current.some((edge) => edge.id === edgeId)
      ? current
      : [...current, { id: edgeId, source: source.id, sourcePort: sourcePort.id, target: node.id, targetPort }]);
    setConnection(null);
    setPicker(null);
    setStatus(`Captured ${sourcePort.label} as “${prefLabel}” on ${node.title}.`);
  };
  const removeForEachCaptureForConnection = (edge: CanvasEdge) => {
    const target = nodeMap.get(edge.target);
    if (target?.kind !== 'for_each' || !target.forEachCall || !edge.targetPort.startsWith('input:')) return;
    const inputId = edge.targetPort.slice('input:'.length);
    if (inputId === 'items') {
      updateForEachItemSchema(target, { type: 'json' });
      return;
    }
    if (['item', 'index', 'key'].includes(inputId)) return;
    setWorkflowStructures((current) => ({
      subgraphs: (current.subgraphs || []).map((definition) =>
        definition.id === target.forEachCall?.subgraph_id && definition.version === target.forEachCall?.version
          ? {
              ...definition,
              inputs: definition.inputs.filter((input) => input.id !== inputId),
            }
          : definition,
      ),
    }));
    setNodes((current) => current.map((candidate) => candidate.id === target.id && candidate.dynamicPorts
      ? { ...candidate, dynamicPorts: {
          ...candidate.dynamicPorts,
          inputs: candidate.dynamicPorts.inputs.filter((port) => port.id !== `input:${inputId}`),
        } }
      : candidate));
  };
  const exposeLoopOutput = () => {
    const activeConnection = connectionRef.current;
    if (!loopEditor || !activeConnection) return;
    const source = nodeMap.get(activeConnection.source);
    const sourcePort = source && nodePorts(nodeCapability(source)).outputs.find(
      (port) => port.id === activeConnection.sourcePort,
    );
    if (!source || !sourcePort?.schema || !['operation', 'subgraph_call', 'for_each'].includes(source.kind)) {
      setConnection(null);
      setStatus('Workflow outputs require a typed operation or function output.');
      return;
    }
    const baseId = sourcePort.id.replace(/[^A-Za-z0-9_]/g, '_') || 'output';
    let outputId = baseId;
    let suffix = 2;
    while (loopEditor.definition.outputs.some((output) => output.id === outputId)) {
      outputId = `${baseId}_${suffix++}`;
    }
    const presentation = outputPortPresentation(
      nodeCapability(source), sourcePort, source.parameters || {},
    );
    const output = {
      id: outputId,
      schema: sourcePort.schema,
      source_operation: Number(source.id),
      source_port: sourcePort.id,
      pref_label: presentation.label,
      definition: presentation.description || '',
    };
    const definition = { ...loopEditor.definition, outputs: [...loopEditor.definition.outputs, output] };
    syncLoopOutputDefinition(definition);
    const edgeId = `${source.id}-${sourcePort.id}-${LOOP_OUTPUT_NODE_ID}-${outputId}`;
    setEdges((current) => [...current, {
      id: edgeId, source: source.id, sourcePort: sourcePort.id,
      target: LOOP_OUTPUT_NODE_ID, targetPort: outputId,
    }]);
    setConnection(null);
    setStatus(`Exposed ${source.title} · ${sourcePort.label} as loop output “${outputId}”.`);
  };
  const finishOnCanvas = (event: ReactMouseEvent) => {
    const activeConnection = connectionRef.current;
    if (!activeConnection) return;
    setPicker({ ...toWorld(event), source: activeConnection.source, sourcePort: activeConnection.sourcePort });
    setConnection(null);
  };
  const beginEdgeReconnect = (event: ReactMouseEvent, edge: CanvasEdge) => {
    event.stopPropagation();
    setSelectedEdgeId(edge.id);
    removeLoopOutputsForConnections([edge]);
    removeForEachCaptureForConnection(edge);
    setEdges((current) => current.filter((candidate) => candidate.id !== edge.id));
    const source = nodeMap.get(edge.source);
    if (source) {
      setConnection({
        source: edge.source,
        sourcePort: edge.sourcePort,
        point: positionedPort(source, edge.sourcePort, 'output'),
      });
      setStatus('Move the selected connector to a compatible input, or release on the canvas to choose a new node.');
    }
  };
  const deleteNode = (nodeId: string) => {
    const connectedEdges = edges.filter((edge) => edge.source === nodeId || edge.target === nodeId);
    connectedEdges.forEach(removeForEachCaptureForConnection);
    removeLoopOutputsForConnections(connectedEdges);
    setNodes((current) => current.filter((node) => node.id !== nodeId));
    setEdges((current) => current.filter((edge) => edge.source !== nodeId && edge.target !== nodeId));
    setSelectedNodeId(null);
    setStatus('Deleted node and its connected connectors.');
  };
  const requestClearNodeArtifacts = (node: CanvasNode) => {
    if (!client || nodeControlsLocked) return;
    setArtifactCleanupNode(node);
  };
  const clearNodeResults = async (node: CanvasNode) => {
    if (!client || nodeControlsLocked) return;
    setArtifactCleanupNode(null);
    setArtifactCleanupBusy(true);
    setWorkflowBusy(true);
    try {
      await client.clearNodeResults(project.session_id, node.id);
      await refreshArtifacts(true);
      setStatus(`Deleted published output data for ${node.title}.`);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Node result cleanup failed.');
    } finally {
      setArtifactCleanupBusy(false);
      setWorkflowBusy(false);
    }
  };
  useEffect(() => {
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key !== 'Delete' && event.key !== 'Backspace') return;
      if (workspaceWindows?.activeId) return;
      const target = event.target as HTMLElement;
      if (target.matches('input, textarea, select, [contenteditable="true"]')) return;
      if (selectedEdgeId) {
        event.preventDefault();
        const selectedEdge = edges.find((edge) => edge.id === selectedEdgeId);
        if (selectedEdge) {
          removeLoopOutputsForConnections([selectedEdge]);
          removeForEachCaptureForConnection(selectedEdge);
        }
        setEdges((current) => current.filter((edge) => edge.id !== selectedEdgeId));
        setSelectedEdgeId(null);
        setStatus('Deleted connector.');
      } else if (selectedNodeIds.length || selectedNodeId) {
        event.preventDefault();
        const ids = new Set(selectedNodeIds.length ? selectedNodeIds : selectedNodeId ? [selectedNodeId] : []);
        const connectedEdges = edges.filter((edge) => ids.has(edge.source) || ids.has(edge.target));
        connectedEdges.forEach(removeForEachCaptureForConnection);
        removeLoopOutputsForConnections(connectedEdges);
        setNodes((current) => current.filter((node) => !ids.has(node.id)));
        setEdges((current) => current.filter((edge) => !ids.has(edge.source) && !ids.has(edge.target)));
        setSelectedNodeIds([]);
        setSelectedNodeId(null);
        setStatus('Deleted node and its connected connectors.');
      }
    };
    window.addEventListener('keydown', handleKeyDown);
    return () => window.removeEventListener('keydown', handleKeyDown);
  }, [edges, loopEditor, workspaceWindows?.activeId, removeForEachCaptureForConnection, removeLoopOutputsForConnections,
    selectedEdgeId, selectedNodeId, selectedNodeIds, setStatus]);
  const openForEachBody = (node: CanvasNode) => {
    const call = node.kind === 'for_each' ? node.forEachCall :
      node.kind === 'subgraph_call' ? node.subgraphCall : undefined;
    if (!call || (loopEditor && node.kind !== 'subgraph_call')) return;
    let parent = loopEditor || undefined;
    let structures = workflowStructures.subgraphs || [];
    if (parent) {
      const saved = collectForEachBodyDefinition(parent.definition, nodes, edges,
        capabilities, workflowRevision, workflowMetadata, workflowDefinitionRevision, parent.isFunction);
      parent = { ...parent, definition: saved };
      structures = [...structures.filter((item) => item.id !== saved.id || item.version !== saved.version), saved];
      setWorkflowStructures({ subgraphs: structures });
    }
    const isFunction = node.kind === 'subgraph_call';
    const existing = structures.find(
      (definition) => definition.id === call.subgraph_id &&
        definition.version === call.version,
    );
    const definition: WorkflowSubgraphDefinition = existing || {
      id: call.subgraph_id,
      version: call.version,
      inputs: isFunction ? [] : [{ id: 'item', schema: { type: 'json' }, targets: [] }],
      outputs: [], operations: [], connections: [],
    };
    const bodyCanvas = workflowToCanvas({
      metadata: {
        name: 'For each body', description: 'One iteration of the loop.',
        schema_version: 3, workflow_id: definition.id, version: 1, definition_revision: 1,
      },
      operations: definition.operations,
      connections: definition.connections,
      subgraphs: structures,
      subgraph_calls: definition.subgraph_calls,
      for_each_calls: definition.for_each_calls,
      conditional_calls: definition.conditional_calls,
      control_connections: definition.control_connections,
    }, capabilities);
    const boundaryNodes = forEachBodyBoundaryNodes(definition, capabilities, isFunction, bodyCanvas.nodes);
    const boundaryEdges: CanvasEdge[] = [];
    for (const input of definition.inputs) {
      for (const target of input.targets || []) boundaryEdges.push({
        id: `${LOOP_INPUT_NODE_ID}-${input.id}-${target.operation_id}-${target.target_port}`,
        source: LOOP_INPUT_NODE_ID, sourcePort: input.id,
        target: String(target.operation_id), targetPort: target.target_port,
      });
    }
    for (const output of definition.outputs) {
      if (!output.source_operation || !output.source_port) continue;
      boundaryEdges.push({
        id: `${output.source_operation}-${output.source_port}-${LOOP_OUTPUT_NODE_ID}-${output.id}`,
        source: String(output.source_operation), sourcePort: output.source_port,
        target: LOOP_OUTPUT_NODE_ID, targetPort: output.id,
      });
    }
    setLoopEditor({ nodeId: node.id, subgraphId: definition.id,
      rootNodes: nodes, rootEdges: edges, definition, isFunction, parent, viewport: { scale, offset } });
    pendingSubgraphViewport.current = 'fit';
    setNodes([...bodyCanvas.nodes, ...boundaryNodes]);
    setEdges([
      ...boundaryEdges.filter((edge) => edge.source === LOOP_INPUT_NODE_ID),
      ...bodyCanvas.edges,
      ...boundaryEdges.filter((edge) => edge.target === LOOP_OUTPUT_NODE_ID),
    ]);
    nextId.current = nextCanvasNodeNumber(bodyCanvas.nodes);
    setSelectedNodeId(null);
    setSelectedNodeIds([]);
    setSelectedEdgeId(null);
    setStatus(`Editing the body of ${node.title}.`);
  };
  const closeForEachBody = () => {
    if (!loopEditor) return;
    const definition = collectForEachBodyDefinition(loopEditor.definition, nodes, edges,
      capabilities, workflowRevision, workflowMetadata, workflowDefinitionRevision, loopEditor.isFunction);
    const { inputs, outputs } = definition;
    setWorkflowStructures((current) => ({ subgraphs: [
      ...(current.subgraphs || []).filter((item) => item.id !== definition.id || item.version !== definition.version),
      definition,
    ] }));
    const restoredNodes = loopEditor.rootNodes.map((node) => {
      if (node.subgraphCall?.subgraph_id === definition.id && node.subgraphCall.version === definition.version)
        return { ...node, dynamicPorts: subgraphNodePorts(definition) };
      if (node.forEachCall?.subgraph_id === definition.id && node.forEachCall.version === definition.version)
        return { ...node, dynamicPorts: forEachNodePorts(definition, capabilities) };
      return node;
    });
    pendingSubgraphViewport.current = loopEditor.viewport;
    setNodes(restoredNodes);
    nextId.current = nextCanvasNodeNumber(restoredNodes);
    setEdges(loopEditor.rootEdges);
    setLoopEditor(loopEditor.parent || null);
    setSelectedNodeId(null);
    setSelectedNodeIds([]);
    setStatus(`Updated the parent workflow with ${definition.operations.length} body operation(s), ` +
      `${inputs.length} input(s), and ${outputs.length} output(s). Save the workflow to persist these changes.`);
  };
  const addNode = (template: NodeTemplate) => {
    if (!picker) return;
    const id = String(nextId.current++);
    const source = picker.source;
    const sourceNode = source ? nodeMap.get(source) : undefined;
    const position = sourceNode
      ? connectedNodePosition(sourceNode, nodes)
      : { x: picker.x - NODE_WIDTH / 2, y: picker.y - NODE_HEIGHT / 2 };
    const sourcePort = sourceNode
      ? nodePorts(nodeCapability(sourceNode)).outputs.find((port) => port.id === picker.sourcePort)
      : undefined;
    const itemSchema = sourcePort?.schema?.type === 'array' && sourcePort.schema.items
      ? sourcePort.schema.items
      : { type: 'json' };
    const forEachCall = template.kind === 'for_each' ? {
      id: Number(id),
      subgraph_id: `for_each_body_${id}`,
      version: 1,
      max_iterations: 10000,
      max_work_items: 100000,
      empty_input_policy: 'fail' as const,
    } : undefined;
    const forEachDefinition: WorkflowSubgraphDefinition | undefined = forEachCall ? {
      id: forEachCall.subgraph_id,
      version: 1,
      inputs: [{ id: 'item', schema: itemSchema, targets: [] }],
      outputs: [],
      operations: [],
      connections: [],
    } : undefined;
    const functionDefinition = template.subgraph && workflowStructures.subgraphs?.find((definition) =>
      definition.id === template.subgraph?.id && definition.version === template.subgraph?.version);
    const node: CanvasNode = {
      id,
      kind: template.kind,
      title: template.title,
      description: template.description,
      x: position.x,
      y: position.y,
      outputsToCanvas: template.outputsToCanvas,
      capabilityId: template.capabilityId,
      projectEntry: template.projectEntry,
      parameters: template.capabilityId
        ? defaultParameters(
            capabilities.operations.find((item) => item.canonical_id === template.capabilityId) as BackendCapability,
          )
        : {},
      ...(template.capabilityId && capabilities.operations.find((item) => item.canonical_id === template.capabilityId)?.variable_action === 'create'
        ? { parameters: { ...defaultParameters(capabilities.operations.find((item) => item.canonical_id === template.capabilityId) as BackendCapability),
            name: newVariableName(declaredVariables(currentWorkflow, capabilities.operations)) } }
        : {}),
      ...(forEachCall ? {
        forEachCall,
        dynamicPorts: forEachNodePorts(forEachDefinition, capabilities),
      } : {}),
      ...(template.kind === 'if' ? { dynamicPorts: ifNodePorts(capabilities) } : {}),
      ...(template.subgraph ? {
        subgraphCall: { id: Number(id), subgraph_id: template.subgraph.id, version: template.subgraph.version },
        dynamicPorts: subgraphNodePorts(functionDefinition),
      } : {}),
    };
    if (forEachDefinition) {
      setWorkflowStructures((current) => ({ subgraphs: [...(current.subgraphs || []), forEachDefinition] }));
    }
    setNodes((current) => [...current, node]);
    if (source) {
      const targetCapability = template.capabilityId
        ? capabilities.operations.find((item) => item.canonical_id === template.capabilityId)
        : undefined;
      const sourceIsExecution = sourcePort?.schema?.type === 'execution';
      const targetCapabilityForCanvas = canvasNodeCapability({
        id, kind: template.kind, title: template.title, description: template.description,
        x: position.x, y: position.y, outputsToCanvas: template.outputsToCanvas,
        capabilityId: template.capabilityId,
        dynamicPorts: node.dynamicPorts,
      }, capabilities.operations);
      const targetPort = sourceIsExecution
        ? nodePorts(targetCapabilityForCanvas).inputs.find((port) =>
            port.schema?.type === 'execution' && portMatchesPort(sourcePort, port))?.id || ''
        : template.kind === 'subgraph_call'
          ? subgraphNodePorts(functionDefinition).inputs.find((port) =>
              sourcePort && portMatchesPort(sourcePort, nodePorts(canvasNodeCapability(node, capabilities.operations)).inputs
                .find((candidate) => candidate.id === port.id)!))?.id || ''
        : template.kind === 'for_each'
        ? (sourcePort?.schema?.type === 'array' ? 'input:items' : '')
        : template.kind === 'if'
          ? (sourcePort?.schema?.type === 'boolean' ? 'input:condition' : '')
        : nodePorts(targetCapability).inputs.find((port) => sourcePort && portMatchesPort(sourcePort, port))?.id ||
          (sourcePort
            ? targetCapability?.parameters.find(
                (parameter) => parameter.name !== 'project_path' && portMatchesParameter(sourcePort, parameter),
              )?.name
              ? `parameter:${targetCapability.parameters.find((parameter) => parameter.name !== 'project_path' && portMatchesParameter(sourcePort, parameter))?.name}`
              : ''
            : '');
      if (!targetPort) return;
      setEdges((current) => [
        ...current,
        { id: `${source}-${id}`, source, sourcePort: picker.sourcePort || '', target: id, targetPort,
          ...(sourceIsExecution ? { kind: 'control' as const } : {}) },
      ]);
    }
    setPicker(null);
    setStatus(`Added ${template.title} node.`);
  };
  const availableTemplates = useMemo(() => {
    const standaloneTemplates = nodeTemplates;
    if (!picker?.source) return standaloneTemplates;
    const source = nodeMap.get(picker.source);
    if (!source) return standaloneTemplates;
    const sourceCapability = nodeCapability(source);
    const sourcePort = nodePorts(sourceCapability).outputs.find((port) => port.id === picker.sourcePort);
    return standaloneTemplates.filter((template) => {
      const targetCapability = canvasNodeCapability({
        id: 'template', kind: template.kind, title: template.title, description: template.description,
        x: 0, y: 0, outputsToCanvas: template.outputsToCanvas, capabilityId: template.capabilityId,
      }, capabilities.operations);
      const targetInputs = nodePorts(targetCapability).inputs;
      if (sourcePort?.schema?.type === 'execution')
        return targetInputs.some((port) => port.schema?.type === 'execution' &&
          portMatchesPort(sourcePort, port));
      if (template.kind === 'for_each') return sourcePort?.schema?.type === 'array';
      if (template.kind === 'if') return sourcePort?.schema?.type === 'boolean';
      if (template.subgraph) {
        const definition = workflowStructures.subgraphs?.find((item) =>
          item.id === template.subgraph?.id && item.version === template.subgraph?.version);
        const ports = subgraphNodePorts(definition);
        return ports.inputs.some((port) => sourcePort && portMatchesPort(sourcePort,
          nodePorts(canvasNodeCapability({ id: 'template', kind: 'subgraph_call', title: '', description: '',
            x: 0, y: 0, outputsToCanvas: true, dynamicPorts: ports }, capabilities.operations))
            .inputs.find((candidate) => candidate.id === port.id)!));
      }
      if (source.kind === 'method') return template.kind === 'method';
      if (source.kind === 'operation' || source.kind === 'for_each' || source.kind === 'if' || source.kind === 'subgraph_call' ||
          source.kind === 'subgraph_input')
        return (
          (template.kind === 'operation' || template.kind === 'extract' || template.kind === 'plot') &&
          Boolean(
            sourcePort &&
            (targetInputs.some((port) => portMatchesPort(sourcePort, port)) ||
              targetCapability?.parameters.some(
                (parameter) => parameter.name !== 'project_path' && portMatchesParameter(sourcePort, parameter),
              )),
          )
        );
      return false;
    });
  }, [capabilities.operations, nodeMap, nodeTemplates, picker, workflowStructures.subgraphs]);
  const paletteModules = useMemo(
    () =>
      [
        ...new Set(
          availableTemplates.map((template) => template.module).filter((module): module is string => Boolean(module)),
        ),
      ].sort(),
    [availableTemplates],
  );
  const paletteModuleLabels = useMemo(
    () => new Map(availableTemplates.map((template) => [template.module, template.moduleLabel || template.module || ''])),
    [availableTemplates],
  );
  const paletteSearchQuery = paletteSearch.trim().toLocaleLowerCase();
  const filteredTemplates = useMemo(() => {
    const categorized = availableTemplates.filter((template) => !paletteModule || template.module === paletteModule);
    if (!paletteSearchQuery) return categorized;
    return categorized.filter((template) => {
      const capability = capabilities.operations.find((item) => item.canonical_id === template.capabilityId);
      const ontologyFragment = [
        capability?.canonical_id,
        capability?.label,
        capability?.definition,
        capability?.plugin,
        capability?.plugin_label,
        capability?.module_id,
        capability?.module_label,
      ]
        .filter((value): value is string => typeof value === 'string')
        .join(' ')
        .toLocaleLowerCase();
      return ontologyFragment.includes(paletteSearchQuery);
    });
  }, [availableTemplates, capabilities.operations, paletteModule, paletteSearchQuery]);
  const nodeHeight = (node: CanvasNode): number => {
    const element = Array.from(canvasRef.current?.querySelectorAll<HTMLElement>('[data-canvas-node]') || [])
      .find((candidate) => candidate.dataset.canvasNode === node.id);
    return element?.offsetHeight || NODE_HEIGHT;
  };
  const fitView = (layout: CanvasNode[]) => {
    const canvas = canvasRef.current;
    if (!canvas || !layout.length) return;
    const fitted = fitCanvasNodes(layout, nodeHeight, canvas.clientWidth, canvas.clientHeight);
    setScale(fitted.scale);
    setOffset(fitted.offset);
  };
  const arrangeNodes = () => {
    if (!nodes.length) return;
    arrangeAfterCollapseRef.current = true;
    setNodes((current) => current.map((node) =>
      parametersExpanded(node) ? { ...node, parametersExpanded: false } : node));
  };
  useLayoutEffect(() => {
    if (!arrangeAfterCollapseRef.current) return;
    arrangeAfterCollapseRef.current = false;
    const arranged = arrangeCanvasNodes(nodes, edges, nodeHeight);
    setNodes(arranged);
    fitView(arranged);
    setStatus('Collapsed parameters and arranged nodes by dependency stage.');
  });
  const collapseAllParameters = () => {
    setNodes((current) => current.map((node) =>
      parametersExpanded(node) ? { ...node, parametersExpanded: false } : node));
    setStatus('Collapsed all node parameters.');
  };
  const zoom = (amount: number) =>
    setScale((current) => Math.min(2.8, Math.max(MIN_CANVAS_SCALE, Number((current + amount).toFixed(2)))));
  const openStandalonePicker = () => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    setPicker({
      x: (canvas.clientWidth / 2 - offset.x) / scale,
      y: (canvas.clientHeight / 2 - offset.y) / scale,
    });
  };
  const updateNodeParameter = (nodeId: string, parameterName: string, value: unknown) => {
    const source = nodes.find((node) => node.id === nodeId);
    const updatedParameters = { ...(source?.parameters || {}), [parameterName]: value };
    setNodes((current) =>
      current.map((node) =>
        node.id === nodeId ? { ...node, parameters: updatedParameters } : node,
      ),
    );
    if (!source || source.kind !== 'operation') return;
    const capability = canvasNodeCapability(source, capabilities.operations);
    const changedOutputs = nodePorts(capability).outputs.flatMap((port) => {
      const before = outputPortPresentation(capability, port, source.parameters || {});
      const after = outputPortPresentation(capability, port, updatedParameters);
      return before.label !== after.label || before.description !== after.description
        ? [{ port, presentation: after }]
        : [];
    });
    if (!changedOutputs.length) return;

    let updatedSubgraphs = workflowStructures.subgraphs || [];
    let subgraphsChanged = false;
    for (const { port, presentation } of changedOutputs) {
      if (loopEditor) {
        const outputs = loopEditor.definition.outputs.map((output) =>
          output.source_operation === Number(source.id) && output.source_port === port.id
            ? { ...output, pref_label: presentation.label, definition: presentation.description || '' }
            : output,
        );
        if (outputs.some((output, index) => output !== loopEditor.definition.outputs[index]))
          syncLoopOutputDefinition({ ...loopEditor.definition, outputs });
      }
      for (const edge of edges) {
        if (edge.source !== source.id || edge.sourcePort !== port.id) continue;
        const target = nodes.find((node) => node.id === edge.target);
        if (target?.kind !== 'for_each' || !target.forEachCall || !edge.targetPort.startsWith('input:')) continue;
        const inputId = edge.targetPort.slice('input:'.length);
        if (['items', 'item', 'index', 'key'].includes(inputId)) continue;
        updatedSubgraphs = updatedSubgraphs.map((definition) => {
          if (definition.id !== target.forEachCall?.subgraph_id ||
              definition.version !== target.forEachCall?.version) return definition;
          const inputs = definition.inputs.map((input) => input.id === inputId
            ? {
                ...input,
                pref_label: captureLabel(presentation.label, inputId),
                definition: presentation.description || '',
              }
            : input);
          if (inputs.every((input, index) => input === definition.inputs[index])) return definition;
          subgraphsChanged = true;
          return { ...definition, inputs };
        });
      }
    }
    if (subgraphsChanged) {
      setWorkflowStructures({ subgraphs: updatedSubgraphs });
      setNodes((current) => current.map((node) => {
        const definition = node.kind === 'for_each' && node.forEachCall
          ? updatedSubgraphs.find((item) => item.id === node.forEachCall?.subgraph_id &&
              item.version === node.forEachCall?.version)
          : undefined;
        if (definition) return { ...node, dynamicPorts: forEachNodePorts(definition, capabilities) };
        return node;
      }));
    }
  };
  const openJsonEditor = (node: CanvasNode, parameter: CapabilityParameter) => {
    const id = 'parameter:' + (loopEditor?.nodeId ?? 'root') + ':' + node.id + ':' + parameter.name;
    if (parameterWindows.some((entry) => entry.id === id)) { workspaceWindows?.activate(id); return; }
    const number = nodeNumbers.get(node.id);
    setParameterWindows((current) => [...current, {
      id, nodeId: node.id, scopeId: loopEditor?.subgraphId, nodeNumber: number === undefined ? undefined : String(number),
      nodeTitle: node.title, parameter, value: node.parameters?.[parameter.name],
    }]);
  };
  const addSelectedPaths = async (node: CanvasNode, parameter: CapabilityParameter, folders: boolean) => {
    if (!client) return;
    try {
      const paths = folders ? await client.pickFolders() : await client.pickFiles(fileParameterExtensions(parameter));
      const current: unknown[] = Array.isArray(node.parameters?.[parameter.name])
        ? (node.parameters[parameter.name] as unknown[])
        : [];
      const existing = new Set(
        current.map((item) =>
          typeof item === 'string'
            ? item
            : typeof item === 'object' && item !== null
              ? String((item as Record<string, unknown>).path || '')
              : '',
        ),
      );
      const added = paths
        .filter((path) => !existing.has(path))
        .map((path) => (isSimplePathParameter(parameter) ? path : { path }));
      updateNodeParameter(node.id, parameter.name, [...current, ...added]);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Path selection failed.');
    }
  };
  const chooseSinglePath = async (node: CanvasNode, parameter: CapabilityParameter) => {
    if (!client) return;
    try {
      const paths =
        parameter.path_kind === 'directory'
          ? await client.pickFolders()
          : parameter.path_kind === 'file-output'
            ? [await client.pickSaveFile()]
            : await client.pickFiles(fileParameterExtensions(parameter));
      if (paths[0]) updateNodeParameter(node.id, parameter.name, paths[0]);
    } catch (error) {
      setStatus(error instanceof Error ? error.message : 'Path selection failed.');
    }
  };
  const runEntryOperation = async (
    node: CanvasNode,
    capability: BackendCapability,
    saveBeforeRun = true,
  ): Promise<boolean> => {
    if (!client || !node.capabilityId || nodeControlsLocked) return false;
    if (saveBeforeRun && workflowDirty) {
      const saved = await saveCurrentWorkflow();
      if (!saved) return false;
    }
    const dependencies = await client.dependencies();
    const missing = dependencies.filter(
      (dependency) => dependency.available === false && dependency.required_by?.includes(capability.canonical_id),
    );
    if (missing.length > 0) {
      const names = missing.map((dependency) => `${dependency.label} ${dependency.version}`).join(', ');
      if (!window.confirm(`Install required dependencies: ${names}? This may download files from the network.`))
        return false;
      await client.install_dependencies(
        missing.map((dependency) => dependency.id),
        true,
      );
    }
    setCancellingNodeId(null);
    setNodes((current) => current.map((item) => (item.id === node.id ? { ...item, executionState: 'running' } : item)));
    try {
      const result = await client.run_operation(
        project.session_id,
        node.capabilityId,
        wireParameters(capability, node.parameters || {}),
        node.id,
        loopEditor ? (() => {
          const editors: SubgraphEditor[] = [];
          for (let editor: SubgraphEditor | null = loopEditor; editor; editor = editor.parent || null)
            editors.unshift(editor);
          return scopedExecutionContext(editors, anchorIteration, anchorInventory);
        })() : undefined,
      );
      cancelledOperationIdsRef.current.delete(node.id);
      setCancellingNodeId(null);
      setNodes((current) =>
        current.map((item) =>
          item.id === node.id
            ? { ...item, executionState: 'completed', executionMessage: JSON.stringify(result) }
            : item,
        ),
      );
      await refreshArtifacts(true);
      const cacheHit =
        result !== null && typeof result === 'object' && !Array.isArray(result) && result.cache_hit === true;
      setStatus(
        cacheHit ? `${capability.label} reused cached results; execution skipped.` : `${capability.label} completed.`,
      );
      return true;
    } catch (error) {
      const message = error instanceof Error ? error.message : 'Operation failed.';
      const wasCancelled = cancelledOperationIdsRef.current.delete(node.id);
      setCancellingNodeId(null);
      if (wasCancelled) {
        setNodes((current) =>
          current.map((item) =>
            item.id === node.id ? { ...item, executionState: 'idle', executionMessage: 'Operation cancelled.' } : item,
          ),
        );
        setStatus(`${node.title} cancelled.`);
        return false;
      }
      const artifacts = await refreshArtifacts(true);
      const published = artifacts.some(
        (artifact) =>
          artifact.producer_instance === node.id &&
          artifact.status === 'published' &&
          artifact.workflow_revision === workflowRevision,
      );
      if (published) {
        setNodes((current) =>
          current.map((item) =>
            item.id === node.id
              ? { ...item, executionState: 'completed', executionMessage: `Artifacts published; ${message}` }
              : item,
          ),
        );
        setStatus(`Operation completed and results were published, but the response reported an error: ${message}`);
        return true;
      }
      setNodes((current) =>
        current.map((item) =>
          item.id === node.id ? { ...item, executionState: 'failed', executionMessage: message } : item,
        ),
      );
      setStatus(message);
      return false;
    }
  };
  const runPrerequisiteChain = async (node: CanvasNode) => {
    if (!client || !node.capabilityId || nodeControlsLocked) return;
    const ordered: CanvasNode[] = [];
    const visited = new Set<string>();
    const visiting = new Set<string>();
    const visit = (nodeId: string) => {
      if (visited.has(nodeId) || visiting.has(nodeId)) return;
      visiting.add(nodeId);
      edges.filter((edge) => edge.target === nodeId).forEach((edge) => visit(edge.source));
      visiting.delete(nodeId);
      visited.add(nodeId);
      const upstream = nodeMap.get(nodeId);
      if (upstream && upstream.id !== node.id && upstream.capabilityId) ordered.push(upstream);
    };
    visit(node.id);
    const executionPlan = [...ordered, node];
    if (workflowDirty) {
      const saved = await saveCurrentWorkflow();
      if (!saved) return;
    }
    for (const plannedNode of executionPlan) {
      const capability = nodeCapability(plannedNode);
      if (!capability) {
        setStatus(`Cannot run ${node.title}: an upstream operation is unavailable.`);
        return;
      }
      const completed = await runEntryOperation(plannedNode, capability, false);
      if (!completed) {
        setStatus(`Run chain stopped at ${plannedNode.title}.`);
        return;
      }
    }
    setStatus(`${node.title} and its required upstream operations completed.`);
  };
  const stopOperation = async (node: CanvasNode) => {
    if (!client || node.executionState !== 'running') return;
    cancelledOperationIdsRef.current.add(node.id);
    setCancellingNodeId(node.id);
    try {
      await client.cancelOperation(project.session_id, node.id);
      setNodes((current) =>
        current.map((item) =>
          item.id === node.id ? { ...item, executionMessage: 'Operation cancellation requested.' } : item,
        ),
      );
      setStatus('Operation cancellation requested.');
    } catch (error) {
      cancelledOperationIdsRef.current.delete(node.id);
      setCancellingNodeId(null);
      setStatus(error instanceof Error ? error.message : 'Operation cancellation failed.');
    }
  };
  const workflowExecutionActive = ['queued', 'running', 'cancelling'].includes(workflowState);
  const directOperationActive =
    !workflowExecutionActive && activeWorker?.state === 'running' && activeWorker.operation_id.length > 0;
  const stopActiveExecution = async () => {
    if (!client || workflowBusy) return;
    if (directOperationActive && activeWorker) {
      const node = nodes.find((item) => item.id === activeWorker.operation_id);
      if (node) {
        await stopOperation(node);
        return;
      }
      try {
        cancelledOperationIdsRef.current.add(activeWorker.operation_id);
        setCancellingNodeId(activeWorker.operation_id);
        await client.cancelOperation(project.session_id, activeWorker.operation_id);
      } catch (error) {
        cancelledOperationIdsRef.current.delete(activeWorker.operation_id);
        setCancellingNodeId(null);
        setStatus(error instanceof Error ? error.message : 'Operation cancellation failed.');
      }
      return;
    }
    await workflowAction('cancel');
  };
  const cancellationActive = workflowState === 'cancelling' || cancellingNodeId !== null;
  const runningNodeId = nodes.find((node) => node.executionState === 'running')?.id ?? null;
  const nodeExecutionActive = runningNodeId !== null;
  const nodeControlsLocked = workflowBusy || workflowExecutionActive || nodeExecutionActive;
  const selectedFunctionNode = selectedNodeIds.length === 1
    ? nodes.find((item) => item.id === selectedNodeIds[0] && item.subgraphCall)
    : undefined;
  const selectedNode = selectedNodeId ? nodeMap.get(selectedNodeId) : undefined;
  const selectedCapability = selectedNode ? nodeCapability(selectedNode) : undefined;
  const pickerCapability = pickerCapabilityId
    ? capabilities.operations.find((item) => item.canonical_id === pickerCapabilityId)
    : undefined;
  const documentationCapability = selectedCapability || pickerCapability;
  useEffect(() => {
    if (!documentationFocus) return;
    const frame = window.requestAnimationFrame(() => {
      window.setTimeout(() => {
        const target = Array.from(document.querySelectorAll<HTMLElement>('[data-ontology-focus]')).find(
          (element) =>
            element.dataset.ontologyFocusSection === documentationFocus.section &&
            element.dataset.ontologyFocusKey === documentationFocus.key,
        );
        if (target) {
          const pane = target.closest<HTMLElement>('.sf-node-info-pane');
          if (pane) {
            pane.scrollTo({
              top: Math.max(0, target.offsetTop - pane.clientHeight / 2 + target.offsetHeight / 2),
              behavior: 'smooth',
            });
          }
          target.focus({ preventScroll: true });
        }
      }, 0);
    });
    return () => window.cancelAnimationFrame(frame);
  }, [documentationFocus, documentationCapability]);
  const openNodeDocumentation = (nodeId: string, focus: DocumentationFocus | null = null) => {
    setDocumentationFocus(focus);
    setSelectedNodeId(nodeId);
  };
  return (
    <div
      ref={canvasRef}
      className={`sf-canvas sf-canvas-shell ${gridVisible ? 'grid-visible' : ''} ${interaction?.type === 'pan' ? 'panning' : ''}`}
      data-canvas-surface={surface}
      onMouseDown={beginPan}
      onMouseUp={finishOnCanvas}
      onContextMenu={(event) => {
        if (!suppressContextMenuRef.current) return;
        event.preventDefault();
        suppressContextMenuRef.current = false;
      }}
    >
      <div className="sf-canvas-toolbar" role="group" aria-label="Canvas controls" onMouseDown={(event) => event.stopPropagation()}>
        {onProjectHub ? (
          <button
            type="button"
            className="sf-canvas-control sf-home-button"
            onClick={onProjectHub}
            aria-label="Project Hub"
            title="Project Hub"
          >
            <CanvasControlIcon name="home" />
          </button>
        ) : null}
        <button type="button" className="sf-canvas-control" onClick={() => zoom(0.1)} title="Zoom in" aria-label="Zoom in" disabled={scale >= 2.8}>
          <CanvasControlIcon name="zoomIn" />
        </button>
        <span className="sf-canvas-zoom">{Math.round(scale * 100)}%</span>
        <button type="button" className="sf-canvas-control" onClick={() => zoom(-0.1)} title="Zoom out" aria-label="Zoom out" disabled={scale <= MIN_CANVAS_SCALE}>
          <CanvasControlIcon name="zoomOut" />
        </button>
        <button
          type="button"
          className="sf-canvas-control"
          onClick={arrangeNodes}
          disabled={nodeControlsLocked}
          title="Reset view and arrange nodes"
          aria-label="Reset view and arrange nodes"
        >
          <CanvasControlIcon name="arrange" />
        </button>
        <button
          type="button"
          className="sf-canvas-control"
          onClick={collapseAllParameters}
          disabled={nodeControlsLocked || !nodes.some((node) => parametersExpanded(node))}
          title="Collapse all node parameters"
          aria-label="Collapse all node parameters"
        >
          <CanvasControlIcon name="collapse" />
        </button>
        <button
          type="button"
          className={`sf-canvas-control ${gridVisible ? 'active' : ''}`}
          onClick={() => setGridVisible((value) => !value)}
          title="Toggle grid"
          aria-label="Toggle grid"
          aria-pressed={gridVisible}
        >
          <CanvasControlIcon name="grid" />
        </button>
        <button type="button" className={`sf-canvas-control ${roleLegendVisible ? 'active' : ''}`}
          onClick={() => setRoleLegendVisible((visible) => !visible)}
          aria-label="Node role legend" aria-expanded={roleLegendVisible} title="Node role legend">
          <CanvasControlIcon name="legend" />
        </button>
        <span className="sf-canvas-control-divider" aria-hidden="true" />
        <button
          type="button"
          className="sf-canvas-control"
          onClick={openStandalonePicker}
          disabled={nodeControlsLocked}
          title="Add Operation"
          aria-label="Add Operation"
        >
          <CanvasControlIcon name="add" />
        </button>
        <button type="button" className="sf-canvas-control" onClick={() => openFunctionCreation('selection')}
          disabled={nodeControlsLocked || !selectedNodeIds.length}
          title="Convert selected operations to a workflow function"
          aria-label="Convert selection to workflow function">
          <CanvasControlIcon name="group" />
        </button>
        <button type="button" className="sf-canvas-control" onClick={() => openFunctionCreation('empty')}
          disabled={nodeControlsLocked} title="Create an empty workflow function" aria-label="Create workflow function">
          <CanvasControlIcon name="createFunction" />
        </button>
        <input ref={functionFileInputRef} type="file" accept="application/json,.json" hidden
          onChange={(event) => void importFunction(event)} />
        <button type="button" className="sf-canvas-control" disabled={nodeControlsLocked}
          title="Import workflow function" aria-label="Import workflow function" onClick={() => functionFileInputRef.current?.click()}>
          <CanvasControlIcon name="importFunction" />
        </button>
        <button type="button" className="sf-canvas-control"
          disabled={nodeControlsLocked || !(selectedFunctionNode || loopEditor?.isFunction)}
          title="Export workflow function" aria-label="Export workflow function" onClick={exportSelectedFunction}>
          <CanvasControlIcon name="exportFunction" />
        </button>
        <button type="button" className="sf-canvas-control" onClick={forkSelectedFunction}
          disabled={nodeControlsLocked || !selectedFunctionNode}
          title="Copy the selected workflow function to a new version" aria-label="Create function version">
          <CanvasControlIcon name="versionFunction" />
        </button>
        {loopEditor?.isFunction ? (
          <button type="button" className="sf-canvas-control" title="Edit function interface"
            aria-label="Edit function interface" onClick={() => {
              setFunctionInterfaceError(null);
              setFunctionInterfaceText(JSON.stringify({ inputs: loopEditor.definition.inputs,
                outputs: loopEditor.definition.outputs }, null, 2));
            }}><CanvasControlIcon name="editFunctionInterface" /></button>
        ) : null}
        {loopEditor ? (
          <>
            {anchorContext.loopPath && <label className="sf-canvas-iteration-control">
              Iteration
              <select aria-label="Selected loop iteration" value={anchorContext.iteration ?? 0}
                onChange={(event) => {
                  const path = anchorContext.loopPath!;
                  setAnchorIteration((current) => ({ ...current, [path]: Number(event.target.value) }));
                }}>
                {Array.from(new Set([...(anchorIterations(anchorInventory, anchorContext.loopPath).map((item) => item.index)),
                  anchorContext.iteration ?? 0])).sort((a, b) => a - b).map((index) =>
                  <option key={index} value={index}>{index}</option>)}
              </select>
            </label>}
            <button type="button" className="sf-canvas-control" onClick={closeForEachBody}
              title="Return to the parent workflow" aria-label="Return to parent workflow">
              <CanvasControlIcon name="parentWorkflow" />
            </button>
          </>
        ) : null}
        {surface === 'workflow' && client ? (
          <>
            <input
              ref={workflowFileInputRef}
              type="file"
              accept="application/json,.json"
              onChange={(event) => void applyImportedWorkflow(event)}
              hidden
            />
            <span className="sf-canvas-control-divider" aria-hidden="true" />
            <button
              type="button"
              className={`sf-canvas-control ${workflowDirty ? 'unsaved' : ''}`}
              onClick={() => void saveCurrentWorkflow()}
              disabled={nodeControlsLocked || !workflowLoaded || !workflowDirty}
              title={workflowDirty ? 'Save workflow changes' : 'Workflow is saved'}
              aria-label="Save workflow"
            >
              <CanvasControlIcon name="save" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={openWorkflowMetadataEditor}
              disabled={nodeControlsLocked || !workflowLoaded}
              title="Edit workflow metadata JSON"
              aria-label="Edit workflow metadata"
            >
              <CanvasControlIcon name="metadata" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={discardWorkflowChanges}
              disabled={nodeControlsLocked || !workflowLoaded || !workflowDirty}
              title="Discard changes and reload saved workflow"
              aria-label="Discard workflow changes"
            >
              <CanvasControlIcon name="discard" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={resetWorkflow}
              disabled={nodeControlsLocked}
              title="Reset workflow to empty"
              aria-label="Reset workflow to empty"
            >
              <CanvasControlIcon name="reset" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={undoWorkflowEdit}
              disabled={nodeControlsLocked || !historyAvailability.undo}
              title="Undo workflow edit"
              aria-label="Undo workflow edit"
            >
              <CanvasControlIcon name="undo" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={redoWorkflowEdit}
              disabled={nodeControlsLocked || !historyAvailability.redo}
              title="Redo workflow edit"
              aria-label="Redo workflow edit"
            >
              <CanvasControlIcon name="redo" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => void clearResultCache()}
              disabled={nodeControlsLocked}
              title="Clear cached data and cache history"
              aria-label="Clear cached data and cache history"
            >
              <CanvasControlIcon name="clearCache" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => void clearAllResults()}
              disabled={nodeControlsLocked}
              title="Clear all results"
              aria-label="Clear all results"
            >
              <CanvasControlIcon name="clearResults" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={exportWorkflow}
              disabled={nodeControlsLocked}
              title="Export workflow JSON"
              aria-label="Export workflow JSON"
            >
              <CanvasControlIcon name="exportWorkflow" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => workflowFileInputRef.current?.click()}
              disabled={nodeControlsLocked}
              title="Load workflow JSON"
              aria-label="Load workflow JSON"
            >
              <CanvasControlIcon name="loadWorkflow" />
            </button>
            <span className="sf-canvas-control-divider" aria-hidden="true" />
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => void validateCurrentWorkflow()}
              disabled={nodeControlsLocked}
              title="Validate workflow"
            >
              <CanvasControlIcon name="validate" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => void workflowAction('run')}
              disabled={nodeControlsLocked}
              title="Run workflow"
            >
              <CanvasControlIcon name="run" />
            </button>
            <button
              type="button"
              className="sf-canvas-control"
              onClick={() => void stopActiveExecution()}
              disabled={(!workflowExecutionActive && !directOperationActive) || workflowBusy}
              title={directOperationActive ? 'Cancel operation' : 'Cancel workflow'}
            >
              <CanvasControlIcon name="stop" />
            </button>
          </>
        ) : null}
      </div>
      {roleLegendVisible ? (
        <aside className="sf-node-role-legend" aria-label="Node role legend"
          onMouseDown={(event) => event.stopPropagation()}>
          <div className="sf-node-legend-heading">
            <strong>Node roles</strong>
            <button type="button" className="sf-icon-button sf-close-button" aria-label="Close node role legend"
              onClick={() => setRoleLegendVisible(false)}><i className="fa-solid fa-xmark" /></button>
          </div>
          <div className="sf-node-legend-entries">
            {nodeRoleLegend.map((entry) => (
              <div key={entry.role} data-node-role={entry.role}>
                <div className="sf-node-role-tile"><NodeRoleGlyph role={entry.role} /></div>
                <span>{entry.label}</span>
              </div>
            ))}
          </div>
        </aside>
      ) : null}
      {surface === 'workflow' && !workflowLoaded ? (
        <div className="sf-canvas-workflow-loading" role="status" aria-live="polite">
          <LoadingLogo
            size="large"
            label={
              <>
                <strong>Loading workflow</strong>
              </>
            }
          />
        </div>
      ) : null}
      {surface === 'workflow' && savingWorkflow ? (
        <div className="sf-canvas-workflow-saving" role="status" aria-live="polite">
          <LoadingLogo
            label={
              <>
                <strong>Saving workflow</strong>
                <span>Updating the project definition…</span>
              </>
            }
          />
        </div>
      ) : null}
      {surface === 'workflow' && artifactCleanupBusy ? (
        <div className="sf-canvas-workflow-saving" role="status" aria-live="polite">
          <LoadingLogo
            label={
              <>
                <strong>Cleaning published output</strong>
                <span>Updating the project results…</span>
              </>
            }
          />
        </div>
      ) : null}
      {surface === 'workflow' && cancellationActive ? (
        <div className="sf-canvas-workflow-cancelling" role="status" aria-live="polite">
          <LoadingLogo
            compact
            label={workflowState === 'cancelling' ? 'Cancelling workflow…' : 'Cancelling operation…'}
          />
        </div>
      ) : null}
      {surface === 'workflow' && workflowLoaded && nodes.length === 0 ? (
        <div className="sf-empty-workflow-prompt" onMouseDown={(event) => event.stopPropagation()}>
          <button type="button" onClick={openStandalonePicker} aria-label="Add operation">
            <i className="fa-solid fa-diagram-project" />
            <span>Add operation</span>
          </button>
        </div>
      ) : null}
      <div
        className="sf-canvas-status"
        role="log"
        aria-live="polite"
        aria-label="Canvas activity log"
        onMouseDown={(event) => event.stopPropagation()}
      >
        {workflowLoaded ? (
          <div className="sf-canvas-status-actions">
            <button
              type="button"
              className="sf-icon-button sf-canvas-status-copy"
              aria-label={logCopied ? 'Log copied' : 'Copy activity log'}
              title={logCopied ? 'Log copied' : 'Copy activity log'}
              onClick={() => void copyActivityLog()}
            >
              <i className={`fa-solid ${logCopied ? 'fa-check' : 'fa-copy'}`} aria-hidden="true" />
            </button>
            <button
              type="button"
              className="sf-icon-button sf-canvas-status-copy"
              aria-label="Jump to latest activity"
              title="Jump to latest activity"
              onClick={jumpToLatestActivity}
            >
              <i className="fa-solid fa-arrow-down" aria-hidden="true" />
            </button>
          </div>
        ) : null}
        {surface !== 'workflow' ? (
          <>
            <div className="sf-canvas-status-heading">
              <strong>Explorer terminal</strong>
            </div>
            <div className="sf-canvas-status-current">
              {activeWorker ? (
                <span>
                  Worker {activeWorker.id} · PID {activeWorker.process_id ?? '—'} · {activeWorker.state}
                </span>
              ) : null}
              <span>{status}</span>
            </div>
          </>
        ) : null}
        <div ref={activityLogFeedRef} className="sf-canvas-status-feed">
          {activityLog.map((entry) => (
            <div className={`sf-canvas-status-line ${entry.level}`} key={entry.id}>
              <time>{entry.timestamp}</time>
              <span>{entry.message}</span>
            </div>
          ))}
        </div>
      </div>
      <div
        className="sf-canvas-world"
        style={{
          width: canvasWorldSize.width,
          height: canvasWorldSize.height,
          transform: `translate(${offset.x}px, ${offset.y}px) scale(${scale})`,
        }}
      >
        {selectionBox ? (
          <div
            className="sf-canvas-selection-box"
            style={{
              left: selectionBox.x,
              top: selectionBox.y,
              width: selectionBox.width,
              height: selectionBox.height,
            }}
            aria-hidden="true"
          />
        ) : null}
        <svg
          className="sf-canvas-edges"
          width={canvasWorldSize.width}
          height={canvasWorldSize.height}
          aria-hidden="true"
        >
          {edges.map((edge) => {
            const source = nodeMap.get(edge.source);
            const target = nodeMap.get(edge.target);
            if (!source || !target) return null;
            const from = positionedPort(source, edge.sourcePort, 'output');
            const to = positionedPort(target, edge.targetPort, 'input');
            const bend = Math.max(70, Math.abs(to.x - from.x) * 0.45);
            return (
              <g key={edge.id}>
                <path
                  className={`${connectionTypeClass(typedPort(source, edge.sourcePort, 'output'), edge.sourcePort)}${selectedEdgeId === edge.id ? ' selected' : ''}`}
                  data-canvas-edge={edge.id}
                  d={`M ${from.x} ${from.y} C ${from.x + bend} ${from.y}, ${to.x - bend} ${to.y}, ${to.x} ${to.y}`}
                  onMouseDown={(event) => beginEdgeReconnect(event, edge)}
                  onClick={(event) => {
                    event.stopPropagation();
                    setSelectedEdgeId(edge.id);
                    setSelectedNodeId(null);
                  }}
                />
              </g>
            );
          })}
          {edges.map((edge) => {
            const source = nodeMap.get(edge.source);
            const target = nodeMap.get(edge.target);
            if (!source || !target) return null;
            const targetPort = nodePorts(nodeCapability(target)).inputs.find((port) => port.id === edge.targetPort);
            if (!targetPort?.multiple) return null;
            const incoming = edges.filter((candidate) => candidate.target === edge.target && candidate.targetPort === edge.targetPort);
            const order = incoming.findIndex((candidate) => candidate.id === edge.id) + 1;
            const marker = connectionOrderMarkerPosition(positionedPort(source, edge.sourcePort, 'output'),
              positionedPort(target, edge.targetPort, 'input'), order, incoming.length);
            return (
              <g key={`order-${edge.id}`} className={`sf-canvas-edge-order ${connectionTypeClass(typedPort(source, edge.sourcePort, 'output'), edge.sourcePort)}`} transform={`translate(${marker.x} ${marker.y})`}>
                <rect x={-(String(order).length * 6 + 4) / 2} y="-6" width={String(order).length * 6 + 4} height="12" rx="2" />
                <text textAnchor="middle" dominantBaseline="central">{order}</text>
              </g>
            );
          })}
          {connection
            ? (() => {
                const source = nodeMap.get(connection.source);
                if (!source) return null;
                const from = positionedPort(source, connection.sourcePort, 'output');
                const bend = Math.max(70, Math.abs(connection.point.x - from.x) * 0.45);
                return (
                  <path
                    className={`pending ${connectionTypeClass(typedPort(source, connection.sourcePort, 'output'), connection.sourcePort)}`}
                    d={`M ${from.x} ${from.y} C ${from.x + bend} ${from.y}, ${connection.point.x - bend} ${connection.point.y}, ${connection.point.x} ${connection.point.y}`}
                  />
                );
              })()
            : null}
        </svg>
        {nodes.map((node) => {
          const nodeNumber = nodeNumbers.get(node.id);
          const capability = nodeCapability(node);
          const pluginId = capability?.plugin || 'core';
          const pluginClass = pluginClassName(pluginId);
          const role = nodeRole(node, capability);
          const outputArtifacts = (port: NodePort) => {
            const loopPath = node.forEachCall ? anchorChildPath(anchorContext.path, node.id,
              { id: node.forEachCall.subgraph_id, version: node.forEachCall.version }, true) : undefined;
            const selectedIteration = loopPath ? anchorIteration[loopPath] : anchorContext.iteration;
            const resolved = resolveAnchor(node, port.id, { ...anchorContext, iteration: selectedIteration });
            if (resolved.length) return resolved;
            if (loopEditor || node.subgraphCall || node.forEachCall) return [];
            const nodeKey = node.id;
            const outputId = node.kind === 'for_each' && port.id.startsWith('output:') ? port.id.slice(7) : port.id;
            const resultId = nodeOutputResultIds[nodeKey]?.[outputId];
            if (resultId) return currentResults.filter((item) => item.status === 'published' && item.result_id === resultId);
            if (node.kind !== 'operation' || loopEditor) return [];
            return currentResults.filter((item) => item.status === 'published' && item.producer_instance === node.id &&
              (item.output_port || item.output_port_id ? (item.output_port || item.output_port_id) === outputId :
                artifactContractMatches(item.contract_id, port.semanticContract))).slice(-1);
          };
          const outputArtifact = (port: NodePort) => outputArtifacts(port)[0];
          return (
            <div
              key={node.id}
              data-canvas-node={node.id}
              data-node-role={role}
              className={`sf-canvas-node ${node.kind} sf-plugin-${pluginClass} ${node.executionState === 'running' ? 'running' : ''}${selectedNodeIds.includes(node.id) ? ' selected' : ''}`}
              style={{ left: node.x, top: node.y, '--sf-domain-base': pluginColor(pluginId) } as CSSProperties}
              onMouseDown={(event) => beginNodeDrag(event, node)}
              onMouseUp={(event) => {
                if (loopEditor && node.kind === 'subgraph_output' && connectionRef.current) {
                  event.stopPropagation();
                  exposeLoopOutput();
                  return;
                }
                if (!loopEditor && node.kind === 'for_each' && connectionRef.current) {
                  event.stopPropagation();
                  addForEachInputFromConnection(node);
                  return;
                }
                setInteraction(null);
              }}
            >
              <div className="sf-canvas-node-header">
                <div className="sf-node-header-actions">
                  {nodeNumber !== undefined ? (
                    <span className="sf-node-number" aria-label={`Node ${nodeNumber}`} title={`Node ${nodeNumber}`}>
                      {nodeNumber}
                    </span>
                  ) : null}
                  <button
                    type="button"
                    className="sf-node-info"
                    aria-label={`Open information for ${node.title}`}
                    title="Operation documentation"
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      setDocumentationFocus(null);
                      setSelectedNodeId(node.id);
                    }}
                  >
                    <i className="fa-solid fa-circle-info" />
                  </button>
                  <button
                    type="button"
                    className="sf-node-info sf-node-run-chain"
                    aria-label={`Run prerequisites and ${node.title}`}
                    title="Run required upstream operations and this operation"
                    disabled={!capability || node.kind !== 'operation' || nodeControlsLocked}
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      void runPrerequisiteChain(node);
                    }}
                  >
                    <i className="fa-solid fa-list-check" />
                  </button>
                  <button
                    type="button"
                    className="sf-node-info sf-node-run"
                    aria-label={`Run ${node.title}`}
                    title="Run operation"
                    disabled={!capability || node.kind !== 'operation' || nodeControlsLocked}
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      if (capability) void runEntryOperation(node, capability);
                    }}
                  >
                    <i className="fa-solid fa-play" />
                  </button>
                  <button
                    type="button"
                    className="sf-node-info sf-node-stop"
                    aria-label={`Stop ${node.title}`}
                    title="Stop operation"
                    disabled={workflowExecutionActive || node.executionState !== 'running'}
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      void stopOperation(node);
                    }}
                  >
                    <i className="fa-solid fa-stop" />
                  </button>
                  <button
                    type="button"
                    className="sf-node-info sf-node-delete"
                    aria-label={`Delete ${node.title}`}
                    title="Delete node and connected connectors"
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      deleteNode(node.id);
                    }}
                  >
                    <i className="fa-solid fa-trash" />
                  </button>
                  <button
                    type="button"
                    className="sf-node-info sf-node-clear-artifacts"
                    aria-label={`Delete output data for ${node.title}`}
                    title="Delete published output data"
                    disabled={nodeControlsLocked || !client}
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={(event) => {
                      event.stopPropagation();
                      requestClearNodeArtifacts(node);
                    }}
                  >
                    <i className="fa-solid fa-eraser" />
                  </button>
                </div>
                <NodeIdentity node={node} capability={capability} role={role} />
                {!capability && node.kind === 'operation' ? (
                  <span role="status">Operation definition unavailable</span>
                ) : null}
              </div>
              {nodePorts(capability).inputs.length ? (
                <section className="sf-node-section sf-node-inputs">
                  <h4>Inputs</h4>
                  {nodePorts(capability).inputs.map((declaredPort) => {
                    const port = connectedInputPresentation(node, capability, declaredPort);
                    return (
                      <div key={port.id}>
                        <div className="sf-node-port-row">
                          <button
                            type="button"
                            className={`sf-node-port input ${typeClass(visualPortTypeKey(port))}`}
                            data-canvas-anchor={`${node.id}|input|${port.id}`}
                            aria-label={`Connect to ${node.title} input ${port.label}${port.multiple ? ', accepts multiple connections; numbered wires show connection order' : ''}`}
                            onMouseDown={(event) => event.stopPropagation()}
                            onMouseUp={(event) => finishConnection(event, node, port.id)}
                            onMouseEnter={() => showOutputRendererMenu(`input|${node.id}|${port.id}`)}
                            onMouseLeave={hideOutputRendererMenu}
                            onFocus={() => showOutputRendererMenu(`input|${node.id}|${port.id}`)}
                            onBlur={hideOutputRendererMenu}
                          >
                            <i className={typeIcon(visualPortTypeKey(port))} aria-hidden="true" />
                          </button>
                          <button
                            type="button"
                            className="sf-node-ontology-link"
                            title={port.description || port.label}
                            onMouseDown={(event) => event.stopPropagation()}
                            onClick={(event) => {
                              event.stopPropagation();
                              openNodeDocumentation(node.id, { section: 'inputs', key: port.id });
                            }}
                          >
                            {port.label}
                            {port.required ? ' *' : ''}
                            {port.multiple ? ' · multiple' : ''}
                          </button>
                          {hoveredOutputAnchor === `input|${node.id}|${port.id}` &&
                            renderAnchorResults(node, port, inputAnchorResults(node, port.id), `input|${node.id}|${port.id}`)}
                        </div>
                      </div>
                    );
                  })}
                </section>
              ) : null}
              <section className="sf-node-section sf-node-outputs">
                <h4>Outputs</h4>
                {nodePorts(capability).outputs.length ? (
                  nodePorts(capability).outputs.map((declaredPort) => {
                    const port = outputPortPresentation(capability, declaredPort, node.parameters || {});
                    return (
                    <div
                      className={`sf-node-port-row output ${outputArtifact(port) ? 'has-artifact' : ''}`}
                      key={port.id}
                    >
                      <button
                        type="button"
                        className="sf-node-ontology-link"
                        title={port.description || port.label}
                        onMouseDown={(event) => event.stopPropagation()}
                        onClick={(event) => {
                          event.stopPropagation();
                          openNodeDocumentation(node.id, { section: 'outputs', key: port.id });
                        }}
                      >
                        {port.label}
                      </button>
                      <button
                        type="button"
                        className={`sf-node-port output ${connectionTypeClass(visualPortTypeKey(port), port.id)} ${outputArtifact(port) ? 'available' : ''}`}
                        data-canvas-anchor={`${node.id}|output|${port.id}`}
                        aria-label={`Connect from ${node.title} output ${port.label}`}
                        onMouseDown={(event) => beginConnection(event, node, port.id)}
                        onMouseEnter={() => showOutputRendererMenu(`${node.id}|${port.id}`)}
                        onFocus={() => showOutputRendererMenu(`${node.id}|${port.id}`)}
                        onBlur={hideOutputRendererMenu}
                        onMouseLeave={hideOutputRendererMenu}
                        onMouseUp={(event) => event.stopPropagation()}
                        onDoubleClick={(event) => {
                          event.stopPropagation();
                          pendingConnectionRef.current = null;
                          setConnection(null);
                          const artifact = outputArtifact(port);
                          if (artifact) openDefaultArtifactViewer(artifact as ResultRecord, node.id, port.label);
                        }}
                        onClick={(event) => {
                          if (event.detail !== 2) return;
                          event.stopPropagation();
                          pendingConnectionRef.current = null;
                          setConnection(null);
                          const artifact = outputArtifact(port);
                          if (artifact) openDefaultArtifactViewer(artifact as ResultRecord, node.id, port.label);
                        }}
                      >
                        <i className={typeIcon(visualPortTypeKey(port))} aria-hidden="true" />
                      </button>
                      {renderAnchorResults(node, port, outputArtifacts(port), `${node.id}|${port.id}`)}
                    </div>
                    );
                  })
                ) : (
                  <div className="sf-node-empty">{capability ? 'No declared outputs' : 'Outputs unavailable'}</div>
                )}
              </section>
              {capability && capability.parameters.length > 0 ? (
                <>
                  <button
                    type="button"
                    className="sf-node-section-toggle"
                    onMouseDown={(event) => event.stopPropagation()}
                    onClick={() => setNodes((current) => current.map((item) => item.id === node.id
                      ? { ...item, parametersExpanded: !parametersExpanded(item) } : item))}
                  >
                    <span>Parameters</span>
                    {!parametersExpanded(node) ? (
                      <span
                        className="sf-node-parameter-summary-port"
                        data-canvas-parameter-summary={node.id}
                        title="Parameter connectors; expand Parameters to edit individual connections"
                        aria-label="Collapsed parameter connectors"
                      >
                        <i className="fa-solid fa-sliders" aria-hidden="true" />
                      </span>
                    ) : null}
                    <i
                      className={`fa-solid fa-chevron-${parametersExpanded(node) ? 'up' : 'down'}`}
                    />
                  </button>
                  {parametersExpanded(node) ? (
                    <div className="sf-canvas-node-parameters" onMouseDown={(event) => event.stopPropagation()}>
                      {capability.parameters.map((parameter) => {
                        const value = node.parameters?.[parameter.name];
                        if (isTableParameter(parameter)) {
                          return (
                            <div className="sf-canvas-parameter" key={parameter.name}>
                              <button
                                type="button"
                                className={`sf-node-parameter-port ${typeClass(parameterTypeKey(parameter))}`}
                                data-canvas-anchor={`${node.id}|input|parameter:${parameter.name}`}
                                aria-label={`Connect to ${node.title} parameter ${parameter.label || parameter.name}`}
                                onMouseDown={(event) => event.stopPropagation()}
                                onMouseUp={(event) => finishConnection(event, node, `parameter:${parameter.name}`)}
                              >
                                <i className={typeIcon(parameterTypeKey(parameter))} aria-hidden="true" />
                              </button>
                              <div className="sf-canvas-parameter-heading">
                                <button
                                  type="button"
                                  className="sf-node-ontology-link"
                                  onMouseDown={(event) => event.stopPropagation()}
                                  onClick={(event) => {
                                    event.stopPropagation();
                                    openNodeDocumentation(node.id, { section: 'parameters', key: parameter.name });
                                  }}
                                >
                                  {parameter.label || parameter.name}
                                </button>
                              </div>
                              <div className="sf-json-parameter-actions">
                                <button
                                  type="button"
                                  className="sf-button secondary"
                                  onClick={() => openJsonEditor(node, parameter)}
                                >
                                  <i className={typeIcon(parameterTypeKey(parameter))} /> Edit
                                </button>
                              </div>
                            </div>
                          );
                        }
                        if (isFileListParameter(parameter)) {
                          const entries = Array.isArray(value) ? value : [];
                          return (
                            <div className="sf-canvas-parameter" key={parameter.name}>
                              <button
                                type="button"
                                className={`sf-node-parameter-port ${typeClass(parameterTypeKey(parameter))}`}
                                data-canvas-anchor={`${node.id}|input|parameter:${parameter.name}`}
                                aria-label={`Connect to ${node.title} parameter ${parameter.label || parameter.name}`}
                                onMouseDown={(event) => event.stopPropagation()}
                                onMouseUp={(event) => finishConnection(event, node, `parameter:${parameter.name}`)}
                              >
                                <i className={typeIcon(parameterTypeKey(parameter))} aria-hidden="true" />
                              </button>
                              <div className="sf-canvas-parameter-heading">
                                <button
                                  type="button"
                                  className="sf-node-ontology-link"
                                  onMouseDown={(event) => event.stopPropagation()}
                                  onClick={(event) => {
                                    event.stopPropagation();
                                    openNodeDocumentation(node.id, { section: 'parameters', key: parameter.name });
                                  }}
                                >
                                  {parameter.label || parameter.name}
                                </button>
                                <span>
                                  {parameter.extensions?.length ? `.${parameter.extensions.join(', .')}` : ''}
                                  {parameter.directory_extensions?.length
                                    ? ` · folders: .${parameter.directory_extensions.join(', .')}`
                                    : ''}
                                </span>
                              </div>
                              <div className="sf-canvas-parameter-actions">
                                <button
                                  type="button"
                                  className="sf-button secondary"
                                  onClick={() => openJsonEditor(node, parameter)}
                                >
                                  <i className={typeIcon(parameterTypeKey(parameter))} /> Edit
                                </button>
                                <button
                                  type="button"
                                  className="sf-button secondary"
                                  onClick={() => void addSelectedPaths(node, parameter, false)}
                                >
                                  <i className="fa-solid fa-file" /> Choose files
                                </button>
                                <button
                                  type="button"
                                  className="sf-button secondary"
                                  onClick={() => void addSelectedPaths(node, parameter, true)}
                                >
                                  <i className="fa-solid fa-folder" /> Choose folders
                                </button>
                              </div>
                              <small className="sf-canvas-file-summary">
                                {entries.length
                                  ? `${entries.length} path${entries.length === 1 ? '' : 's'} selected`
                                  : 'No paths selected'}
                              </small>
                              {entries.map((entry, index) => {
                                const isSimplePath = isSimplePathParameter(parameter);
                                const record =
                                  typeof entry === 'object' && entry !== null ? (entry as Record<string, unknown>) : {};
                                const pathValue = typeof entry === 'string' ? entry : String(record.path || '');
                                return (
                                  <div className="sf-canvas-file-entry" key={`${pathValue || 'new'}-${index}`}>
                                    <input
                                      aria-label={`Path ${index + 1}`}
                                      value={pathValue}
                                      placeholder="path"
                                      onChange={(event) => {
                                        const next = entries.map((item, itemIndex) =>
                                          itemIndex === index
                                            ? isSimplePath
                                              ? event.target.value
                                              : { ...record, path: event.target.value }
                                            : item,
                                        );
                                        updateNodeParameter(node.id, parameter.name, next);
                                      }}
                                    />
                                    {!isSimplePath ? (
                                      <>
                                        <input
                                          aria-label={`Replicate ${index + 1}`}
                                          value={String(record.replicate_name || '')}
                                          placeholder="Replicate"
                                          onChange={(event) => {
                                            const next = entries.map((item, itemIndex) =>
                                              itemIndex === index
                                                ? { ...record, replicate_name: event.target.value }
                                                : item,
                                            );
                                            updateNodeParameter(node.id, parameter.name, next);
                                          }}
                                        />
                                        <input
                                          aria-label={`Blank ${index + 1}`}
                                          value={String(record.blank_name || '')}
                                          placeholder="Blank"
                                          onChange={(event) => {
                                            const next = entries.map((item, itemIndex) =>
                                              itemIndex === index
                                                ? { ...record, blank_name: event.target.value }
                                                : item,
                                            );
                                            updateNodeParameter(node.id, parameter.name, next);
                                          }}
                                        />
                                      </>
                                    ) : null}
                                    <button
                                      type="button"
                                      className="sf-button secondary"
                                      onClick={() =>
                                        updateNodeParameter(
                                          node.id,
                                          parameter.name,
                                          entries.filter((_, itemIndex) => itemIndex !== index),
                                        )
                                      }
                                    >
                                      Remove
                                    </button>
                                  </div>
                                );
                              })}
                            </div>
                          );
                        }
                        const variableOptions = parameter.name === 'name' &&
                          (capability.variable_action === 'get' || capability.variable_action === 'set')
                          ? declaredVariables(currentWorkflow, capabilities.operations, capability) : undefined;
                        const constrainedValues = Array.isArray(parameter.schema.enum)
                          ? parameter.schema.enum.filter(
                              (candidate) =>
                                candidate === null || ['string', 'number', 'boolean'].includes(typeof candidate),
                            )
                          : [];
                        const scalarType = String(
                          Array.isArray(parameter.schema.type) ? parameter.schema.type[0] : parameter.schema.type,
                        );
                        const isDecimalParameter = ['number', 'real', 'float', 'double'].includes(scalarType);
                        return (
                          <div className="sf-canvas-parameter" key={parameter.name}>
                            <button
                              type="button"
                              className={`sf-node-parameter-port ${typeClass(parameterTypeKey(parameter))}`}
                              data-canvas-anchor={`${node.id}|input|parameter:${parameter.name}`}
                              aria-label={`Connect to ${node.title} parameter ${parameter.label || parameter.name}`}
                              onMouseDown={(event) => event.stopPropagation()}
                              onMouseUp={(event) => finishConnection(event, node, `parameter:${parameter.name}`)}
                            >
                              <i className={typeIcon(parameterTypeKey(parameter))} aria-hidden="true" />
                            </button>
                            <div className="sf-canvas-parameter-heading">
                              <button
                                type="button"
                                className="sf-node-ontology-link"
                                onMouseDown={(event) => event.stopPropagation()}
                                onClick={(event) => {
                                  event.stopPropagation();
                                  openNodeDocumentation(node.id, { section: 'parameters', key: parameter.name });
                                }}
                              >
                                {parameter.label || parameter.name}
                              </button>
                            </div>
                            {isJsonParameter(parameter) ? (
                              <div className="sf-json-parameter-actions">
                                <button
                                  type="button"
                                  className="sf-button secondary"
                                  onClick={() => openJsonEditor(node, parameter)}
                                >
                                  <i className={typeIcon(parameterTypeKey(parameter))} /> Edit
                                </button>
                              </div>
                            ) : (
                              <div
                                className={isSimplePathParameter(parameter) ? 'sf-canvas-scalar-path-row' : undefined}
                              >
                                {variableOptions ? (
                                  <select aria-label="Variable name" value={typeof value === 'string' ? value : ''}
                                    onChange={(event) => updateNodeParameter(node.id, parameter.name, event.target.value)}>
                                    <option value="">Select a variable</option>
                                    {typeof value === 'string' && value && !variableOptions.includes(value)
                                      ? <option value={value}>{value} (missing)</option> : null}
                                    {variableOptions.map((name) => <option key={name} value={name}>{name}</option>)}
                                  </select>
                                ) : constrainedValues.length > 0 ? (
                                  <select
                                    value={
                                      constrainedValues.some(
                                        (candidate) => String(candidate) === parameterInputValue(parameter, value),
                                      )
                                        ? parameterInputValue(parameter, value)
                                        : ''
                                    }
                                    onChange={(event) =>
                                      updateNodeParameter(
                                        node.id,
                                        parameter.name,
                                        scalarInputValue(parameter, event.target.value),
                                      )
                                    }
                                  >
                                    {!parameter.required ? <option value="">Select an option</option> : null}
                                    {constrainedValues.map((candidate) => (
                                      <option key={String(candidate)} value={String(candidate)}>
                                        {String(candidate)}
                                      </option>
                                    ))}
                                  </select>
                                ) : (
                                  <input
                                    type={
                                      scalarType === 'boolean'
                                        ? 'checkbox'
                                        : isDecimalParameter
                                          ? 'text'
                                          : scalarType === 'integer'
                                            ? 'number'
                                            : 'text'
                                    }
                                    {...(scalarType === 'boolean'
                                      ? {
                                          checked: Boolean(
                                            value ?? parameter.default ?? parameter.schema.default ?? false,
                                          ),
                                          onChange: (event: ChangeEvent<HTMLInputElement>) =>
                                            updateNodeParameter(node.id, parameter.name, event.target.checked),
                                        }
                                      : {
                                          value: parameterInputValue(parameter, value),
                                          inputMode: isDecimalParameter ? 'decimal' : undefined,
                                          pattern: isDecimalParameter
                                            ? '[+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+)(?:[eE][+-]?\\d+)?'
                                            : undefined,
                                          'aria-invalid':
                                            isDecimalParameter &&
                                            parameterInputValue(parameter, value).trim() !== '' &&
                                            !Number.isFinite(Number(parameterInputValue(parameter, value))),
                                          onChange: (event: ChangeEvent<HTMLInputElement>) =>
                                            updateNodeParameter(
                                              node.id,
                                              parameter.name,
                                              isDecimalParameter
                                                ? event.target.value
                                                : scalarInputValue(parameter, event.target.value),
                                            ),
                                          onBlur: isDecimalParameter
                                            ? (event: ChangeEvent<HTMLInputElement>) => {
                                                const raw = event.target.value.trim();
                                                if (!raw) {
                                                  updateNodeParameter(node.id, parameter.name, null);
                                                } else if (Number.isFinite(Number(raw))) {
                                                  updateNodeParameter(node.id, parameter.name, Number(raw));
                                                } else {
                                                  setStatus(
                                                    `${parameter.label || parameter.name} must be a finite number.`,
                                                  );
                                                }
                                              }
                                            : undefined,
                                        })}
                                  />
                                )}
                                {isSimplePathParameter(parameter) ? (
                                  <button
                                    type="button"
                                    className="sf-icon-button sf-canvas-path-picker"
                                    aria-label={`Choose ${parameter.label || parameter.name}`}
                                    title="Choose file or folder"
                                    onClick={() => void chooseSinglePath(node, parameter)}
                                  >
                                    <i className="fa-solid fa-folder-open" aria-hidden="true" />
                                  </button>
                                ) : null}
                              </div>
                            )}
                          </div>
                        );
                      })}
                    </div>
                  ) : null}
                </>
              ) : null}
              {((!loopEditor && node.kind === 'for_each') || node.kind === 'subgraph_call') ? (
                <button
                  type="button"
                  className="sf-node-info sf-node-edit-loop"
                  aria-label={`Edit the body of ${node.title}`}
                  title={node.kind === 'subgraph_call' ? 'Edit workflow function' : 'Edit loop body'}
                  onMouseDown={(event) => event.stopPropagation()}
                  onClick={(event) => {
                    event.stopPropagation();
                    openForEachBody(node);
                  }}
                >
                  <i className="fa-solid fa-pen-to-square" />
                </button>
              ) : null}
            </div>
          );
        })}
      </div>
      {functionCreation ? (
        <div className="sf-dialog-backdrop sf-canvas-confirmation-backdrop" role="presentation"
          onMouseDown={() => setFunctionCreation(null)}>
          <form className="sf-dialog sf-canvas-confirmation-dialog" role="dialog" aria-modal="true"
            aria-labelledby="sf-function-create-title" onMouseDown={(event) => event.stopPropagation()}
            onSubmit={(event) => { event.preventDefault(); submitFunctionCreation(); }}>
            <div className="sf-dialog-heading">
              <h2 id="sf-function-create-title">{functionCreation === 'selection' ? 'Convert selection to function' : 'Create workflow function'}</h2>
              <button type="button" className="sf-icon-button sf-close-button" aria-label="Close function creation"
                onClick={() => setFunctionCreation(null)}><i className="fa-solid fa-xmark" /></button>
            </div>
            <label>Function identifier
              <input autoFocus value={functionIdentifier} onFocus={(event) => event.target.select()}
                onChange={(event) => { setFunctionIdentifier(event.target.value); setFunctionCreationError(null); }} />
            </label>
            {functionCreationError ? <p role="alert" className="sf-json-editor-error">{functionCreationError}</p> : null}
            <div className="sf-dialog-actions">
              <button type="button" className="sf-button secondary" onClick={() => setFunctionCreation(null)}>Cancel</button>
              <button type="submit" className="sf-button primary">Create function</button>
            </div>
          </form>
        </div>
      ) : null}
      {metadataEditorOpen ? (
        <WorkspaceWindow id="workflow-metadata" title="Workflow metadata" kind="JSON editor"
          subtitle="Edit workflow metadata or add any extra JSON entries."
          backdropClassName="sf-json-editor-overlay" className="sf-json-editor-modal"
          closeLabel="Close metadata editor" onClose={() => setMetadataEditorOpen(false)}>
            <textarea
              value={metadataEditorText}
              onChange={(event) => {
                setMetadataEditorText(event.target.value);
                setMetadataEditorError(null);
              }}
              spellCheck={false}
              aria-label="Workflow metadata JSON"
            />
            {metadataEditorError ? <p className="sf-json-editor-error">{metadataEditorError}</p> : null}
            <footer>
              <button type="button" className="sf-button secondary" onClick={() => setMetadataEditorOpen(false)}>
                Cancel
              </button>
              <button type="button" className="sf-button primary" onClick={() => void saveWorkflowMetadata()}>
                Validate and apply
              </button>
            </footer>
        </WorkspaceWindow>
      ) : null}
      {functionInterfaceText !== null ? (
        <WorkspaceWindow id="function-interface" title="Function interface" kind="JSON editor"
          subtitle="Edit typed inputs, outputs, labels and descriptions. Connect ports on the canvas."
          backdropClassName="sf-json-editor-overlay" className="sf-json-editor-modal"
          closeLabel="Close function interface" onClose={() => setFunctionInterfaceText(null)}>
          <textarea aria-label="Function interface JSON" value={functionInterfaceText} spellCheck={false}
            onChange={(event) => { setFunctionInterfaceText(event.target.value); setFunctionInterfaceError(null); }} />
          {functionInterfaceError ? <p className="sf-json-editor-error">{functionInterfaceError}</p> : null}
          <footer><button type="button" className="sf-button secondary" onClick={() => setFunctionInterfaceText(null)}>Cancel</button>
            <button type="button" className="sf-button primary" onClick={applyFunctionInterface}>Apply</button></footer>
        </WorkspaceWindow>
      ) : null}
      {artifactCleanupNode ? (
        <div
          className="sf-dialog-backdrop sf-canvas-confirmation-backdrop"
          role="presentation"
          onMouseDown={() => setArtifactCleanupNode(null)}
        >
          <section
            className="sf-dialog sf-canvas-confirmation-dialog"
            role="dialog"
            aria-modal="true"
            aria-labelledby="sf-clear-artifacts-title"
            onMouseDown={(event) => event.stopPropagation()}
          >
            <div className="sf-dialog-heading">
              <div>
                <h2 id="sf-clear-artifacts-title">Delete published output data?</h2>
                <small>
                  This removes all published results created by <strong>{artifactCleanupNode.title}</strong> while
                  keeping the workflow node and its parameters.
                </small>
              </div>
              <button
                type="button"
                className="sf-icon-button"
                aria-label="Close cleanup confirmation"
                onClick={() => setArtifactCleanupNode(null)}
              >
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            <div className="sf-dialog-actions">
              <button type="button" className="sf-button secondary" onClick={() => setArtifactCleanupNode(null)}>
                Cancel
              </button>
              <button
                type="button"
                className="sf-button primary"
                onClick={() => void clearNodeResults(artifactCleanupNode)}
              >
                Delete published data
              </button>
            </div>
          </section>
        </div>
      ) : null}
      {picker ? (
        <div className="sf-canvas-picker sf-operation-deck" onMouseDown={(event) => event.stopPropagation()}>
          <div className="sf-operation-deck-heading">
            <div>
              <strong>{surface === 'explorer' ? 'Choose an operation' : 'Choose the next operation'}</strong>
            </div>
            <button
              type="button"
              className="sf-icon-button sf-close-button"
              aria-label="Close operation palette"
              onClick={() => {
                setPicker(null);
                setPickerCapabilityId(null);
              }}
            >
              <i className="fa-solid fa-xmark" />
            </button>
          </div>
          <div className="sf-operation-deck-search">
            <i className="fa-solid fa-magnifying-glass" aria-hidden="true" />
            <input
              aria-label="Search operation ontology"
              placeholder="Search ontology (regex)"
              value={paletteSearch}
              onChange={(event) => setPaletteSearch(event.target.value)}
            />
            <select
              aria-label="Filter operations by module"
              value={paletteModule}
              onChange={(event) => setPaletteModule(event.target.value)}
            >
              <option value="">All modules</option>
              {paletteModules.map((module) => (
                <option value={module} key={module}>
                  {paletteModuleLabels.get(module) || module}
                </option>
              ))}
            </select>
          </div>
          <div className="sf-operation-deck-list">
            {filteredTemplates.map((template) => {
              const capability = capabilities.operations.find((item) => item.canonical_id === template.capabilityId);
              const ports = nodePorts(capability);
              const role = nodeRole({ kind: template.kind }, capability);
              const metadata = `${template.pluginLabel || template.plugin || 'core'} · ${template.moduleLabel || template.module || 'base'} · ${ports.inputs.length} input${ports.inputs.length === 1 ? '' : 's'} · ${ports.outputs.length} output${ports.outputs.length === 1 ? '' : 's'}`;
              return (
                <article
                  className={`sf-operation-deck-card sf-operation-deck-card-${operationDeckDensity(template.title, metadata)}`}
                  key={template.id}
                  data-plugin={template.plugin || 'unknown'}
                  data-node-role={role}
                >
                  <div className="sf-operation-deck-card-content">
                    <strong><span className="sf-node-palette-role"><NodeRoleGlyph role={role} /></span>{template.title}</strong>
                    <small>{metadata}</small>
                  </div>
                  <button
                    type="button"
                    className="sf-icon-button"
                    aria-label={`Read about ${template.title}`}
                    disabled={!template.capabilityId}
                    onClick={() => setPickerCapabilityId(template.capabilityId || null)}
                  >
                    <i className="fa-solid fa-circle-info" />
                  </button>
                  <button type="button" className="sf-button" onClick={() => addNode(template)}>
                    Add
                  </button>
                </article>
              );
            })}
          </div>
          {!filteredTemplates.length ? (
            <div className="sf-operation-deck-empty">No compatible capability is available for this connection.</div>
          ) : null}
        </div>
      ) : null}
      {documentationCapability ? (
        <div
          className="sf-side-pane-backdrop sf-node-info-backdrop"
          onMouseDown={(event) => {
            if (event.target === event.currentTarget) {
              setDocumentationFocus(null);
              setSelectedNodeId(null);
              setPickerCapabilityId(null);
            }
          }}
        >
          <aside className="sf-side-pane sf-node-info-pane" onMouseDown={(event) => event.stopPropagation()}>
            <div className="sf-node-info-heading">
              <div>
                <h2>{documentationCapability.label}</h2>
              </div>
              <button
                type="button"
                className="sf-icon-button sf-close-button"
                aria-label="Close operation documentation"
                onClick={() => {
                  setDocumentationFocus(null);
                  setSelectedNodeId(null);
                  setPickerCapabilityId(null);
                }}
              >
                <i className="fa-solid fa-xmark" />
              </button>
            </div>
            <p>{documentationCapability.definition}</p>
            {documentationCapability.interface.guidance ? (
              <section className="sf-node-info-guidance">
                <h3>Guidance</h3>
                <p>{documentationCapability.interface.guidance}</p>
              </section>
            ) : null}
            <section>
              <h3>Inputs</h3>
              {nodePorts(documentationCapability).inputs.map((port) => (
                <div
                  className="sf-info-row"
                  key={port.id}
                  data-ontology-focus="true"
                  data-ontology-focus-section="inputs"
                  data-ontology-focus-key={port.id}
                  tabIndex={-1}
                >
                  {ontologyPortTerm(port) && onOpenOntologyWiki ? (
                    <button
                      type="button"
                      className="sf-ontology-term-link"
                      onClick={() => onOpenOntologyWiki(ontologyPortTerm(port))}
                    >
                      {port.label}
                    </button>
                  ) : (
                    <strong>{port.label}</strong>
                  )}
                  <span>
                    {port.required ? 'required' : 'optional'}
                    {port.multiple ? ' · multiple connections' : ''}
                    {port.description ? (
                      <>
                        <br />
                        <small>{port.description}</small>
                      </>
                    ) : null}
                    {portOntologyDetails(port).map((detail) => (
                      <Fragment key={detail}>
                        <br />
                        <small>{detail}</small>
                      </Fragment>
                    ))}
                  </span>
                </div>
              ))}
            </section>
            <section>
              <h3>Outputs</h3>
              {nodePorts(documentationCapability).outputs.map((port) => {
                const workflowContext = selectedNode
                  ? workflowOutputContext(selectedCapability, port, selectedNode.parameters || {})
                  : {};
                return (
                  <div
                    className="sf-info-row"
                    key={port.id}
                    data-ontology-focus="true"
                    data-ontology-focus-section="outputs"
                    data-ontology-focus-key={port.id}
                    tabIndex={-1}
                  >
                    {ontologyPortTerm(port) && onOpenOntologyWiki ? (
                      <button
                        type="button"
                        className="sf-ontology-term-link"
                        onClick={() => onOpenOntologyWiki(ontologyPortTerm(port))}
                      >
                        {port.label}
                      </button>
                    ) : (
                      <strong>{port.label}</strong>
                    )}
                    <span>
                      {port.description || 'value'}
                      {workflowContext.label ? (
                        <>
                          <br />
                          <small>Workflow label: {workflowContext.label}</small>
                        </>
                      ) : null}
                      {workflowContext.definition ? (
                        <>
                          <br />
                          <small>Workflow definition: {workflowContext.definition}</small>
                        </>
                      ) : null}
                      {portOntologyDetails(port).map((detail) => (
                        <Fragment key={detail}>
                          <br />
                          <small>{detail}</small>
                        </Fragment>
                      ))}
                    </span>
                  </div>
                );
              })}
            </section>
            <section>
              <h3>Parameters</h3>
              {documentationCapability.parameters.map((parameter) => (
                <div
                  className="sf-info-row"
                  key={parameter.name}
                  data-ontology-focus="true"
                  data-ontology-focus-section="parameters"
                  data-ontology-focus-key={parameter.name}
                  tabIndex={-1}
                >
                  {onOpenOntologyWiki ? (
                    <button
                      type="button"
                      className="sf-ontology-term-link"
                      onClick={() => onOpenOntologyWiki(parameter.name)}
                    >
                      {parameter.label || parameter.name}
                    </button>
                  ) : (
                    <strong>{parameter.label || parameter.name}</strong>
                  )}
                  <span>
                    {parameter.description || parameter.schema.type || 'value'}
                    <br />
                    <small>type: {schemaTypeLabel(parameter.schema)}</small>
                    {parameterOntologyDetails(parameter).map((detail) => (
                      <Fragment key={detail}>
                        <br />
                        <small>{detail}</small>
                      </Fragment>
                    ))}
                    {parameter.default !== undefined || parameter.schema.default !== undefined ? (
                      <>
                        <br />
                        <small>Default: {JSON.stringify(parameter.default ?? parameter.schema.default)}</small>
                      </>
                    ) : null}
                    {Array.isArray(parameter.schema.examples) && parameter.schema.examples.length ? (
                      <>
                        <br />
                        <small>
                          Examples:{' '}
                          {JSON.stringify(
                            parameter.schema.examples.length === 1
                              ? parameter.schema.examples[0]
                              : parameter.schema.examples,
                          )}
                        </small>
                      </>
                    ) : null}
                  </span>
                </div>
              ))}
            </section>
          </aside>
        </div>
      ) : null}
      {parameterWindows.map((entry) => <ParameterWorkspaceWindow key={entry.id} id={entry.id}
        nodeNumber={entry.nodeNumber} nodeTitle={entry.nodeTitle} parameter={entry.parameter}
        initialValue={entry.value} client={client} scopeAvailable={entry.scopeId === loopEditor?.subgraphId}
        onClose={() => setParameterWindows((current) => current.filter((item) => item.id !== entry.id))}
        onSave={(value) => {
          if (entry.scopeId !== loopEditor?.subgraphId) return;
          updateNodeParameter(entry.nodeId, entry.parameter.name, value);
          setParameterWindows((current) => current.filter((item) => item.id !== entry.id));
        }} />)}
      {resultWindows.map((entry) => <ResultWorkspaceWindow key={entry.id} id={entry.id}
        nodeNumber={entry.nodeNumber} title={entry.title} artifact={entry.artifact} mode={entry.mode}
        viewerId={entry.viewerId} viewerName={entry.viewerName} sessionId={project.session_id} pluginApi={pluginApi} resultLabels={resultLabels} currentResults={viewerResults} client={client}
        onClose={() => setResultWindows((current) => current.filter((item) => item.id !== entry.id))} />)}
    </div>
  );
}
