import { useEffect, useMemo, useRef, useState } from 'react';
import { resultSourceKey } from '../../../framework/artifacts/liveResult';
import type { ResultRecord } from '../../../framework/backend/streamfindApiClient';
import type { JsonValue } from '../../../framework/backend/protocol';
import type { ViewerComponentProps, ViewerQuery } from '../../../framework/viewers/viewerTypes';
import { VisualizationRenderer } from '../../../framework/visualization/VisualizationRenderer';
import type { VisualizationSpec } from '../../../framework/visualization/visualizationTypes';

export const NUMERIC_ARRAY_CONTRACTS = ['https://streamfind.dev/catalogue/core#real_array', 'https://streamfind.dev/catalogue/core#integer_array', 'https://streamfind.dev/catalogue/core#numeric_sd'] as const;
const MAX_PLOT_POINTS = 100_000;

export function isNumericArrayArtifact(query: ViewerQuery): boolean {
  return query.representation === 'json' && query.artifact?.shape === 'array' &&
    query.artifact.dimensions?.length === 1 && ['float64', 'int64'].includes(query.artifact.element_type ?? '');
}

export function isNumericVector(result: ResultRecord): boolean {
  return isNumericArrayArtifact({ semanticType: result.contract_id, representation: result.representation, artifact: result.artifact });
}

export function plotPoints(x: JsonValue | undefined, y: JsonValue | undefined): { x: number[]; y: number[]; sampled: boolean } | null {
  if (!Array.isArray(x) || !Array.isArray(y) || x.length !== y.length) return null;
  const xs: number[] = [], ys: number[] = [];
  const stride = x.length <= MAX_PLOT_POINTS ? 1 : Math.ceil(x.length / (MAX_PLOT_POINTS / 2));
  // Preserve extrema in each block so narrow peaks remain visible in large arrays.
  for (let start = 0; start < x.length; start += stride) {
    let min = -1, max = -1;
    for (let i = start; i < Math.min(start + stride, x.length); i++) {
      if (typeof x[i] !== 'number' || typeof y[i] !== 'number' || !Number.isFinite(x[i]) || !Number.isFinite(y[i])) continue;
      if (min < 0 || (y[i] as number) < (y[min] as number)) min = i;
      if (max < 0 || (y[i] as number) > (y[max] as number)) max = i;
    }
    for (const i of [...new Set([min, max])].filter((n) => n >= 0).sort((a, b) => a - b)) {
      xs.push(x[i] as number); ys.push(y[i] as number);
    }
  }
  return { x: xs, y: ys, sampled: stride > 1 };
}

function label(result: ResultRecord, resultLabels?: Record<string, string>): string {
  if (resultLabels?.[result.result_id]) return resultLabels[result.result_id];
  const node = result.node_number ?? result.producer_instance;
  return `${node} ${result.output_port ?? result.output_port_id ?? result.contract_id}`;
}

export function NumericArrayPlotViewer({ context }: ViewerComponentProps) {
  const selected = context.artifact;
  const client = context.pluginApi?.client;
  const [results, setResults] = useState<ResultRecord[]>(selected ? [selected] : []);
  const sourcesRef = useRef(new Map<string, ResultRecord>(selected ? [[resultSourceKey(selected), selected]] : []));
  const initialized = useRef(false);
  const [xKey, setXKey] = useState(selected ? resultSourceKey(selected) : '');
  const [yKey, setYKey] = useState(selected ? resultSourceKey(selected) : '');
  const [mode, setMode] = useState<'lines' | 'markers'>('lines');
  const [values, setValues] = useState<Record<string, JsonValue>>({});
  const [error, setError] = useState('');
  const [themeRevision, setThemeRevision] = useState(0);

  useEffect(() => {
    const observer = new MutationObserver(() => setThemeRevision((n) => n + 1));
    observer.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    return () => observer.disconnect();
  }, []);
  useEffect(() => {
    if (!selected || (!client && !context.currentResults)) return;
    let active = true;
    const inventoryRequest = context.currentResults ? Promise.resolve(context.currentResults) : client!.currentResults(context.sessionId);
    void inventoryRequest.then((inventory) => {
      if (!active) return;
      const candidates = inventory.filter(isNumericVector);
      for (const candidate of candidates) sourcesRef.current.set(resultSourceKey(candidate), candidate);
      setResults(candidates);
      if (initialized.current) return;
      if (!candidates.some((r) => resultSourceKey(r) === resultSourceKey(selected))) return;
      initialized.current = true;
      const siblings = candidates.filter((r) => r.producer_instance === selected.producer_instance && r.run_id === selected.run_id);
      const x = siblings.find((r) => (r.output_port ?? r.output_port_id) === 'x_values');
      const y = siblings.find((r) => (r.output_port ?? r.output_port_id) === 'y_values');
      if (x && y) { setXKey(resultSourceKey(x)); setYKey(resultSourceKey(y)); }
      else {
        const other = siblings.find((r) => r.result_id !== selected.result_id) ??
          candidates.find((r) => r.result_id !== selected.result_id && r.artifact?.dimensions?.[0] === selected.artifact?.dimensions?.[0]);
        if (other) { setXKey(resultSourceKey(selected)); setYKey(resultSourceKey(other)); }
      }
    }).catch((reason: unknown) => { if (active) setError(reason instanceof Error ? reason.message : 'Unable to load numeric results.'); });
    return () => { active = false; };
  }, [client, context.currentResults, context.sessionId, selected?.result_id]);

  const xResult = results.find((r) => resultSourceKey(r) === xKey);
  const yResult = results.find((r) => resultSourceKey(r) === yKey);
  const xId = xResult?.result_id ?? '';
  const yId = yResult?.result_id ?? '';
  useEffect(() => {
    if (!client || !xId || !yId) return;
    let active = true;
    setError('');
    const ids = [...new Set([xId, yId])];
    void Promise.all(ids.map(async (id) => [id, values[id] ??
      (id === selected?.result_id && selected.payload !== undefined ? selected.payload : await client.resultPayload(context.sessionId, id))] as const))
      .then((entries) => { if (active) setValues((current) => ({ ...current, ...Object.fromEntries(entries) })); })
      .catch((reason: unknown) => { if (active) setError(reason instanceof Error ? reason.message : 'Unable to load array data.'); });
    return () => { active = false; };
    // Values are cached by immutable result ID.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [client, context.sessionId, xId, yId, selected?.result_id]);

  const points = useMemo(() => plotPoints(values[xId], values[yId]), [values, xId, yId]);
  const spec = useMemo<VisualizationSpec | null>(() => {
    if (!points?.x.length || !xResult || !yResult) return null;
    const css = getComputedStyle(document.documentElement);
    const text = css.getPropertyValue('--sf-text').trim() || 'currentColor';
    const grid = css.getPropertyValue('--sf-border').trim() || 'transparent';
    const background = css.getPropertyValue('--sf-surface-raised').trim() || 'transparent';
    return {
      schema: 'streamfind.visualization/v1', visualization_id: 'core.numeric-array-plot',
      semantic_type: 'numeric_arrays', title: 'Numeric arrays', data_mode: 'inline',
      renderer: { engine: 'plotly', renderer_id: 'core.plotly', spec_version: '1' },
      payload: { data: [{ type: 'scattergl', mode, x: points.x, y: points.y, name: label(yResult, context.resultLabels) }],
        layout: { autosize: true, margin: { l: 65, r: 20, t: 20, b: 55 },
          xaxis: { title: { text: label(xResult, context.resultLabels) }, gridcolor: grid },
          yaxis: { title: { text: label(yResult, context.resultLabels) }, gridcolor: grid },
          paper_bgcolor: background, plot_bgcolor: background, font: { color: text }, hovermode: 'closest' },
        config: { responsive: true, displaylogo: false } },
      provenance: { source_result_ids: [...new Set([xId, yId])], producer_operation_id: 'core.numeric-array-plot', producer_node_id: context.nodeId ?? 'viewer' },
      fallback: { description: 'Numeric array plot unavailable.' },
    };
  }, [points, xResult, yResult, mode, xId, yId, context.nodeId, context.resultLabels, themeRevision]);
  const lastSpec = useRef<VisualizationSpec | null>(null);
  useEffect(() => { if (spec) lastSpec.current = spec; }, [spec]);

  if (!selected || !client) return <div role="alert">Numeric array data is unavailable.</div>;
  return <div className="sf-numeric-array-viewer">
    <div className="sf-numeric-array-toolbar">
      <label>X axis <select aria-label="X axis" value={xId} onChange={(e) => {
        const result = results.find((r) => r.result_id === e.target.value);
        if (result) { initialized.current = true; setXKey(resultSourceKey(result)); }
      }}>
        {!xResult && <option value="">{sourcesRef.current.has(xKey) ? label(sourcesRef.current.get(xKey)!, context.resultLabels) : 'Waiting for X axis'}</option>}
        {results.map((r) => <option key={r.result_id} value={r.result_id}>{label(r, context.resultLabels)}</option>)}
      </select></label>
      <label>Y axis <select aria-label="Y axis" value={yId} onChange={(e) => {
        const result = results.find((r) => r.result_id === e.target.value);
        if (result) { initialized.current = true; setYKey(resultSourceKey(result)); }
      }}>
        {!yResult && <option value="">{sourcesRef.current.has(yKey) ? label(sourcesRef.current.get(yKey)!, context.resultLabels) : 'Waiting for Y axis'}</option>}
        {results.map((r) => <option key={r.result_id} value={r.result_id}>{label(r, context.resultLabels)}</option>)}
      </select></label>
      <label>Plot <select aria-label="Plot type" value={mode} onChange={(e) => setMode(e.target.value as 'lines' | 'markers')}>
        <option value="lines">Line</option><option value="markers">Dots</option>
      </select></label>
      {points && <span>{points.x.length.toLocaleString()} points{points.sampled ? ' · sampled' : ''}</span>}
    </div>
    <div className="sf-numeric-array-plot">
      {(spec ?? lastSpec.current) && <div style={{ visibility: spec ? 'visible' : 'hidden' }}>
        <VisualizationRenderer spec={(spec ?? lastSpec.current)!} />
      </div>}
      {error ? <div role="alert">{error}</div> : !spec &&
        <div role="status">{!xId || !yId ? 'Waiting for selected results…' : !values[xId] || !values[yId] ? 'Loading arrays…' : 'Select equal-length numeric arrays with finite values.'}</div>}
    </div>
  </div>;
}

