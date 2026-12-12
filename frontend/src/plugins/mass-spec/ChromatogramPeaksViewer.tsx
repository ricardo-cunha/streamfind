import { useEffect, useMemo, useState } from 'react';
import type { ResultQueryFilter, ResultQueryResponse } from '../../framework/backend/streamfindApiClient';
import { LoadingLogo } from '../../framework/ui/LoadingLogo';
import { VisualizationRenderer } from '../../framework/visualization/VisualizationRenderer';
import type { PlotlyTrace, VisualizationSpec } from '../../framework/visualization/visualizationTypes';
import type { ViewerComponentProps } from '../../framework/viewers/viewerTypes';
import { colorsForLegendKeys } from './featurePlotUtils';
import { MassSpecFilterToolbar, type MassSpecFilterValues } from './MassSpecFilterToolbar';
import { buildResultQueryFilter, filterValueMatches, formatFilterValue } from './massSpecFilterUtils';

type PeakRow = Record<string, unknown>;
type PlotTheme = { text: string; grid: string; background: string };

const EMPTY_PEAK_ROWS: PeakRow[] = [];
const PEAK_QUERY_LIMIT = 1024;
const FILTERED_PEAK_QUERY_LIMIT = 2048;
const MAX_POINTS_PER_PEAK = 128;

const SELECT_BY_COLUMNS = [
  ['analysis', 'analysis'],
  ['precursor_mz', 'precursor m/z'],
  ['product_mz', 'product m/z'],
  ['chromatogram_type', 'type'],
  ['signal_type', 'signal'],
  ['detector', 'detector'],
  ['channel', 'channel'],
  ['wavelength_nm', 'wavelength'],
  ['polarity', 'polarity'],
  ['peak_id', 'peak'],
] as const;
const FILTER_COLUMNS = [
  ['analysis', 'Analysis'],
  ['precursor_mz', 'Precursor m/z'],
  ['product_mz', 'Product m/z'],
  ['wavelength_nm', 'Wavelength'],
  ['chromatogram_type', 'Chromatogram type'],
  ['signal_type', 'Signal type'],
  ['detector', 'Detector'],
  ['channel', 'Channel'],
  ['polarity', 'Polarity'],
] as const;
type SelectByColumn = (typeof SELECT_BY_COLUMNS)[number][0];
const DEFAULT_SELECT_BY: SelectByColumn[] = ['analysis', 'precursor_mz', 'product_mz'];

function getPlotTheme(): PlotTheme {
  const readThemeColor = (name: string, fallback: string) =>
    getComputedStyle(document.documentElement).getPropertyValue(name).trim() || fallback;
  return {
    text: readThemeColor('--sf-text', 'currentColor'),
    grid: readThemeColor('--sf-border', 'transparent'),
    background: readThemeColor('--sf-surface-raised', 'transparent'),
  };
}

function text(row: PeakRow, column: string): string {
  const value = row[column];
  if (value === null || value === undefined) return '';
  if (typeof value === 'string') return value;
  if (typeof value === 'number' || typeof value === 'boolean') return String(value);
  try {
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

function number(row: PeakRow, column: string): number {
  const value = Number(row[column]);
  return Number.isFinite(value) ? value : 0;
}

function numericArray(row: PeakRow, column: string): number[] {
  const raw = row[column];
  if (Array.isArray(raw)) return raw.map((value) => (value === null ? Number.NaN : Number(value)));
  if (typeof raw !== 'string' || !raw.trim()) return [];
  try {
    let value: unknown = JSON.parse(raw);
    if (typeof value === 'string') value = JSON.parse(value);
    if (!Array.isArray(value)) return [];
    return value.map((entry) => (entry === null ? Number.NaN : Number(entry)));
  } catch {
    return [];
  }
}

function maxFinite(values: number[]): number {
  let maximum = Number.NEGATIVE_INFINITY;
  for (const value of values) if (Number.isFinite(value) && value > maximum) maximum = value;
  return maximum;
}

function withAlpha(hex: string, alpha: number): string {
  const normalized = hex.replace('#', '');
  if (normalized.length !== 6) {
    const hsl = hex.match(/^hsl\(\s*(-?\d+(?:\.\d+)?)\s+([\d.]+)%\s+([\d.]+)%\s*\)$/i);
    if (!hsl) return hex;
    const hue = (((Number(hsl[1]) % 360) + 360) % 360) / 360;
    const saturation = Math.max(0, Math.min(100, Number(hsl[2]))) / 100;
    const lightness = Math.max(0, Math.min(100, Number(hsl[3]))) / 100;
    const channel = (offset: number) => {
      const k = (offset + hue * 12) % 12;
      const chroma = saturation * Math.min(lightness, 1 - lightness);
      return Math.round(255 * (lightness - chroma * Math.max(-1, Math.min(k - 3, 9 - k, 1))));
    };
    return `rgba(${channel(0)}, ${channel(8)}, ${channel(4)}, ${alpha})`;
  }
  const red = Number.parseInt(normalized.slice(0, 2), 16);
  const green = Number.parseInt(normalized.slice(2, 4), 16);
  const blue = Number.parseInt(normalized.slice(4, 6), 16);
  if (![red, green, blue].every(Number.isFinite)) return hex;
  return `rgba(${red}, ${green}, ${blue}, ${alpha})`;
}

function shortText(value: string, maximum = 42): string {
  if (value.length <= maximum) return value;
  const side = Math.max(8, Math.floor((maximum - 1) / 2));
  return `${value.slice(0, side)}…${value.slice(-side)}`;
}

function compactLegendLabel(row: PeakRow, selectBy: SelectByColumn[]): string {
  const selected = new Set(selectBy);
  const labelParts: string[] = [];
  if (selected.has('analysis')) labelParts.push(shortText(text(row, 'analysis') || '(unassigned)'));
  if (selected.has('precursor_mz') && selected.has('product_mz')) {
    const precursor = text(row, 'precursor_mz');
    const product = text(row, 'product_mz');
    if (precursor || product) labelParts.push(`Q1 ${precursor || '?'} → Q3 ${product || '?'}`);
  } else {
    if (selected.has('precursor_mz')) labelParts.push(`Q1 ${text(row, 'precursor_mz') || '?'}`);
    if (selected.has('product_mz')) labelParts.push(`Q3 ${text(row, 'product_mz') || '?'}`);
  }
  for (const [column, name] of SELECT_BY_COLUMNS) {
    if (!selected.has(column) || column === 'analysis' || column === 'precursor_mz' || column === 'product_mz')
      continue;
    const value = text(row, column);
    if (value) labelParts.push(`${name} ${shortText(value, 24)}`);
  }
  return labelParts.join(' · ') || shortText(text(row, 'chromatogram_id') || 'trace');
}

function rowFilterKey(row: PeakRow, column: string): string {
  return text(row, column) || '(empty)';
}

function filterRows(rows: PeakRow[], filters: MassSpecFilterValues): PeakRow[] {
  return rows.filter((row) =>
    Object.entries(filters).every(
      ([column, values]) => !values.length || filterValueMatches(column, rowFilterKey(row, column), values),
    ),
  );
}

function escapeHoverText(value: string): string {
  return value.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

function hoverNumber(row: PeakRow, column: string, digits = 3): string {
  const raw = text(row, column);
  if (!raw) return '(not available)';
  const value = Number(raw);
  if (!Number.isFinite(value)) return escapeHoverText(raw);
  if (value === 0) return '0';
  if (Math.abs(value) >= 10000 || Math.abs(value) < 0.001) return value.toExponential(3);
  return value.toLocaleString('en-US', { maximumFractionDigits: digits, useGrouping: false });
}

function peakHoverData(row: PeakRow, includePeakDetails = true): string[] {
  const analysis = escapeHoverText(text(row, 'analysis') || '(unassigned)');
  const channelDetails = [
    text(row, 'chromatogram_type'),
    text(row, 'signal_type'),
    text(row, 'detector'),
    text(row, 'channel'),
  ]
    .filter(Boolean)
    .map(escapeHoverText)
    .join(' · ');
  return [
    analysis,
    hoverNumber(row, 'precursor_mz', 4),
    hoverNumber(row, 'product_mz', 4),
    channelDetails,
    hoverNumber(row, 'wavelength_nm', 1),
    includePeakDetails ? escapeHoverText(text(row, 'peak_id')) : '—',
    includePeakDetails ? hoverNumber(row, 'rt', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'rt_start', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'rt_end', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'area') : '—',
    includePeakDetails ? hoverNumber(row, 'height') : '—',
    includePeakDetails ? hoverNumber(row, 'noise') : '—',
    includePeakDetails ? hoverNumber(row, 'snr', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'width', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'fwhm', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'asymmetry', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'sharpness', 2) : '—',
    includePeakDetails ? hoverNumber(row, 'number_points', 0) : '—',
    includePeakDetails
      ? escapeHoverText(text(row, 'integration_status') || '(not available)')
      : 'outside peak integration boundaries',
    includePeakDetails ? escapeHoverText(text(row, 'integration_algorithm') || '(not available)') : '—',
    includePeakDetails ? hoverNumber(row, 'raw_area') : '—',
    includePeakDetails ? hoverNumber(row, 'baseline_area') : '—',
    includePeakDetails ? hoverNumber(row, 'raw_height') : '—',
    includePeakDetails
      ? `Peak ID ${escapeHoverText(text(row, 'peak_id'))}`
      : 'Trace context (outside integration boundaries)',
  ];
}

function peakHoverTemplate(): string {
  // Keep the Plotly extra field empty: it otherwise renders the full SCIEX
  // chromatogram ID as a second, green hover line.
  return [
    '<b>%{customdata[0]}</b> · <b>%{customdata[23]}</b>',
    'Q1 → Q3: %{customdata[1]} → %{customdata[2]}',
    'Channel: %{customdata[3]}',
    'Wavelength: %{customdata[4]} nm',
    'Peak apex RT: %{customdata[6]} s',
    'Integration boundaries: %{customdata[7]}–%{customdata[8]} s · Width: %{customdata[13]} s',
    'Net area: %{customdata[9]} · Peak height: %{customdata[10]}',
    'FWHM: %{customdata[14]} s · Noise: %{customdata[11]} · S/N: %{customdata[12]}',
    'Asymmetry: %{customdata[15]} · Sharpness: %{customdata[16]}',
    'Integration: %{customdata[18]} · %{customdata[19]}',
    'Points: %{customdata[17]} · Raw area: %{customdata[20]} · Baseline area: %{customdata[21]} · Raw height: %{customdata[22]}',
    'Cursor RT: %{x:.2f} s · Intensity: %{y:.4~f}<extra></extra>',
  ].join('<br>');
}

function interpolateAt(x: number[], y: number[], target: number): number | null {
  for (let index = 0; index < x.length; index += 1) {
    if (x[index] === target) return y[index];
    if (index === 0 || x[index - 1] > target || target > x[index]) continue;
    const leftX = x[index - 1];
    const rightX = x[index];
    const leftY = y[index - 1];
    const rightY = y[index];
    if (rightX === leftX) return leftY;
    const fraction = (target - leftX) / (rightX - leftX);
    return leftY + fraction * (rightY - leftY);
  }
  return null;
}

function boundedPeakTrace(
  row: PeakRow,
  x: number[],
  y: number[],
): { x: number[]; y: number[]; baseline: number[] } | null {
  const start = Number(row.rt_start);
  const end = Number(row.rt_end);
  if (!Number.isFinite(start) || !Number.isFinite(end) || end <= start) return null;
  const startY = interpolateAt(x, y, start);
  const endY = interpolateAt(x, y, end);
  if (startY === null || endY === null) return null;
  const windowX = [start];
  const windowY = [startY];
  for (let index = 0; index < x.length; index += 1) {
    if (x[index] > start && x[index] < end) {
      windowX.push(x[index]);
      windowY.push(y[index]);
    }
  }
  windowX.push(end);
  windowY.push(endY);
  const width = end - start;
  const baseline = windowX.map((time) => startY + ((time - start) / width) * (endY - startY));
  return { x: windowX, y: windowY, baseline };
}

function downsamplePeakTrace(x: number[], y: number[], maximumPoints: number): { x: number[]; y: number[] } {
  if (x.length <= maximumPoints) return { x, y };
  const bucketCount = Math.max(1, Math.floor((maximumPoints - 2) / 2));
  const bucketWidth = (x.length - 2) / bucketCount;
  const sampledX = [x[0]];
  const sampledY = [y[0]];
  for (let bucket = 0; bucket < bucketCount; bucket += 1) {
    const start = 1 + Math.floor(bucket * bucketWidth);
    const end = Math.min(x.length - 1, 1 + Math.floor((bucket + 1) * bucketWidth));
    let minIndex = start;
    let maxIndex = start;
    for (let index = start + 1; index < end; index += 1) {
      if (y[index] < y[minIndex]) minIndex = index;
      if (y[index] > y[maxIndex]) maxIndex = index;
    }
    for (const index of minIndex <= maxIndex ? [minIndex, maxIndex] : [maxIndex, minIndex]) {
      if (sampledX[sampledX.length - 1] !== x[index] || sampledY[sampledY.length - 1] !== y[index]) {
        sampledX.push(x[index]);
        sampledY.push(y[index]);
      }
    }
  }
  sampledX.push(x[x.length - 1]);
  sampledY.push(y[y.length - 1]);
  return { x: sampledX, y: sampledY };
}

type ParsedPeak = {
  row: PeakRow;
  x: number[];
  y: number[];
  integrated: { x: number[]; y: number[]; baseline: number[] } | null;
};

type PeakWindow = {
  row: PeakRow;
  start: number;
  end: number;
  apex: number;
  order: number;
};

function parsePeakRows(rows: PeakRow[]): ParsedPeak[] {
  const parsed: ParsedPeak[] = [];
  for (const row of rows) {
    const rawRt = numericArray(row, 'eic_rt');
    const rawIntensity = numericArray(row, 'eic_intensity');
    const pointCount = Math.min(rawRt.length, rawIntensity.length);
    const fullX: number[] = [];
    const fullY: number[] = [];
    for (let index = 0; index < pointCount; index += 1) {
      if (!Number.isFinite(rawRt[index]) || !Number.isFinite(rawIntensity[index])) continue;
      fullX.push(rawRt[index]);
      fullY.push(rawIntensity[index]);
    }
    if (!fullX.length) continue;
    const integratedFull = boundedPeakTrace(row, fullX, fullY);
    const trace = downsamplePeakTrace(fullX, fullY, MAX_POINTS_PER_PEAK);
    const integrated = integratedFull
      ? downsamplePeakTrace(integratedFull.x, integratedFull.y, MAX_POINTS_PER_PEAK)
      : null;
    const integratedBaseline =
      integrated && integratedFull
        ? integrated.x.map((time) => {
            const fraction =
              (time - integratedFull.x[0]) / (integratedFull.x[integratedFull.x.length - 1] - integratedFull.x[0]);
            return (
              integratedFull.y[0] + fraction * (integratedFull.y[integratedFull.y.length - 1] - integratedFull.y[0])
            );
          })
        : null;
    parsed.push({
      row,
      x: trace.x,
      y: trace.y,
      integrated: integrated && integratedBaseline ? { ...integrated, baseline: integratedBaseline } : null,
    });
  }
  return parsed;
}

function medianInterval(intervals: number[]): number {
  if (!intervals.length) return 0;
  const sorted = [...intervals].sort((left, right) => left - right);
  const middle = Math.floor(sorted.length / 2);
  return intervals.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
}

type PeakPlotGroup = {
  row: PeakRow;
  label: string;
  legendKey: string;
  color: string;
  integrations: Array<{ x: number[]; y: number[]; baseline: number[] }>;
  peakWindows: PeakWindow[];
  linePoints: Map<number, number>;
  sampleIntervals: number[];
  lineX: Array<number | null>;
  lineY: Array<number | null>;
  lineData: Array<string[] | null>;
  apexX: number[];
  apexY: number[];
  apexData: string[][];
};

function makePeakSpec(
  peaks: ParsedPeak[],
  resultId: string,
  theme: PlotTheme,
  selectBy: SelectByColumn[],
): VisualizationSpec {
  const groups = new Map<string, PeakPlotGroup>();
  const legendGroups = new Set<string>();
  const hoverDataByRow = new Map<PeakRow, string[]>();
  const orderedPeaks = [...peaks].sort((left, right) => number(left.row, 'rt') - number(right.row, 'rt'));
  for (const peak of orderedPeaks) {
    const { row, x, y, integrated } = peak;
    const legendLabel = compactLegendLabel(row, selectBy);
    const legendKey = JSON.stringify(selectBy.map((column) => text(row, column) || '(empty)'));
    const chromatogramKey = [
      text(row, 'analysis'),
      text(row, 'chromatogram_index') || text(row, 'index') || text(row, 'chromatogram_id'),
      text(row, 'chromatogram_id'),
      text(row, 'channel'),
      text(row, 'polarity'),
      text(row, 'signal_type'),
      text(row, 'chromatogram_type'),
      text(row, 'detector'),
      text(row, 'wavelength_nm'),
      text(row, 'precursor_mz'),
      text(row, 'product_mz'),
      legendKey,
    ].join('\n');
    let group = groups.get(chromatogramKey);
    if (!group) {
      group = {
        row,
        label: legendLabel,
        legendKey,
        color: '',
        integrations: [],
        peakWindows: [],
        linePoints: new Map(),
        sampleIntervals: [],
        lineX: [],
        lineY: [],
        lineData: [],
        apexX: [],
        apexY: [],
        apexData: [],
      };
      groups.set(chromatogramKey, group);
    }
    const peakStart = Number(row.rt_start);
    const peakEnd = Number(row.rt_end);
    const peakApex = Number(row.rt);
    if (Number.isFinite(peakStart) && Number.isFinite(peakEnd) && peakEnd >= peakStart && Number.isFinite(peakApex)) {
      group.peakWindows.push({
        row,
        start: peakStart,
        end: peakEnd,
        apex: peakApex,
        order: group.peakWindows.length,
      });
    }
    for (let index = 1; index < x.length; index += 1) {
      const interval = x[index] - x[index - 1];
      if (Number.isFinite(interval) && interval > 0) group.sampleIntervals.push(interval);
    }
    for (let index = 0; index < x.length; index += 1) {
      if (!group.linePoints.has(x[index])) group.linePoints.set(x[index], y[index]);
    }
    const hoverData = peakHoverData(row);
    hoverDataByRow.set(row, hoverData);
    if (integrated) group.integrations.push(integrated);
    group.apexX.push(number(row, 'rt'));
    group.apexY.push(number(row, 'height') || maxFinite(y));
    group.apexData.push(hoverData);
  }

  // Peak rows carry padded EIC windows, so the same chromatogram samples can
  // appear in several rows. Plot each sample once and attach peak details only
  // to the integration window that actually contains the hovered retention
  // time. Sweep sorted windows alongside the sorted samples instead of
  // filtering and sorting every peak row for every sample.
  for (const group of groups.values()) {
    const points = [...group.linePoints.entries()].sort(([left], [right]) => left - right);
    const windows = [...group.peakWindows].sort((left, right) => left.start - right.start || left.order - right.order);
    const activeWindows: PeakWindow[] = [];
    let nextWindow = 0;
    const traceContextHoverData = peakHoverData(group.row, false);
    const typicalSampleInterval = medianInterval(group.sampleIntervals);
    for (let index = 0; index < points.length; index += 1) {
      const [time, intensity] = points[index];
      if (
        index > 0 &&
        typicalSampleInterval > 0 &&
        time - points[index - 1][0] > Math.max(0.1, 3 * typicalSampleInterval)
      ) {
        // Padded EIC windows can be disjoint. Keep each acquisition segment
        // separate so Plotly does not draw an artificial line through a gap.
        group.lineX.push(null);
        group.lineY.push(null);
        group.lineData.push(null);
      }
      while (nextWindow < windows.length && windows[nextWindow].start <= time + 1e-9) {
        activeWindows.push(windows[nextWindow]);
        nextWindow += 1;
      }
      for (let activeIndex = activeWindows.length - 1; activeIndex >= 0; activeIndex -= 1) {
        if (activeWindows[activeIndex].end < time - 1e-9) activeWindows.splice(activeIndex, 1);
      }
      let owner: PeakWindow | undefined;
      let ownerDistance = Number.POSITIVE_INFINITY;
      for (const candidate of activeWindows) {
        const distance = Math.abs(candidate.apex - time);
        if (
          distance < ownerDistance ||
          (distance === ownerDistance && candidate.order < (owner?.order ?? Number.POSITIVE_INFINITY))
        ) {
          owner = candidate;
          ownerDistance = distance;
        }
      }
      group.lineX.push(time);
      group.lineY.push(intensity);
      group.lineData.push(owner ? (hoverDataByRow.get(owner.row) ?? traceContextHoverData) : traceContextHoverData);
    }
  }

  const legendColors = colorsForLegendKeys([...groups.values()].map((group) => group.legendKey));
  for (const group of groups.values()) group.color = legendColors.get(group.legendKey) ?? 'var(--sf-accent)';

  const traces: PlotlyTrace[] = [];
  // Keep each peak as an independent closed subpath, but batch all of a
  // chromatogram's fill geometry into one SVG trace. Null separators prevent
  // Plotly from connecting neighboring peak polygons while avoiding one trace
  // per peak, which is costly for large filtered result sets.
  for (const group of groups.values()) {
    const fillX: Array<number | null> = [];
    const fillY: Array<number | null> = [];
    for (const integration of group.integrations) {
      const baseline = integration.baseline.map((value, index) => Math.min(value, integration.y[index]));
      for (let index = 0; index < integration.x.length; index += 1) {
        fillX.push(integration.x[index]);
        fillY.push(integration.y[index]);
      }
      for (let index = integration.x.length - 1; index >= 0; index -= 1) {
        fillX.push(integration.x[index]);
        fillY.push(baseline[index]);
      }
      fillX.push(null);
      fillY.push(null);
    }
    if (fillX.length) {
      traces.push({
        type: 'scatter',
        mode: 'lines',
        showlegend: false,
        legendgroup: group.legendKey,
        line: { color: group.color, width: 0 },
        x: fillX,
        y: fillY,
        fill: 'toself',
        fillcolor: withAlpha(group.color, 0.28),
        connectgaps: false,
        hoverinfo: 'skip',
      });
    }
  }
  for (const group of groups.values()) {
    const showLegend = !legendGroups.has(group.legendKey);
    legendGroups.add(group.legendKey);
    traces.push({
      type: 'scattergl',
      mode: 'lines',
      name: group.label,
      showlegend: showLegend,
      legendgroup: group.legendKey,
      line: { color: group.color, width: 1.8 },
      x: group.lineX,
      y: group.lineY,
      customdata: group.lineData,
      hovertemplate: peakHoverTemplate(),
    });
    traces.push({
      type: 'scattergl',
      mode: 'markers',
      name: `${group.label} apex`,
      legendgroup: group.legendKey,
      showlegend: false,
      marker: { color: group.color, size: 8, symbol: 'diamond' },
      x: group.apexX,
      y: group.apexY,
      customdata: group.apexData,
      hovertemplate: peakHoverTemplate(),
    });
  }
  return {
    schema: 'streamfind.visualization/v1',
    visualization_id: 'mass_spec.chromatogram_peaks_viewer',
    semantic_type: 'mass_spec.chromatogram_peaks',
    title: 'Chromatogram peak windows',
    data_mode: 'inline',
    renderer: { engine: 'plotly', renderer_id: 'core.plotly', spec_version: '1' },
    payload: {
      data: traces,
      layout: {
        autosize: true,
        margin: { l: 65, r: 20, t: 20, b: 50 },
        xaxis: {
          title: { text: 'Retention time (s)', font: { color: theme.text } },
          gridcolor: theme.grid,
          linecolor: theme.text,
          tickfont: { color: theme.text },
          zerolinecolor: theme.grid,
        },
        yaxis: {
          title: { text: 'Intensity', font: { color: theme.text } },
          gridcolor: theme.grid,
          linecolor: theme.text,
          tickfont: { color: theme.text },
          zerolinecolor: theme.grid,
        },
        hovermode: 'closest',
        showlegend: peaks.length > 1,
        legend: { bgcolor: theme.background, font: { color: theme.text } },
        paper_bgcolor: theme.background,
        plot_bgcolor: theme.background,
        font: { color: theme.text },
        hoverlabel: { bgcolor: theme.background, font: { color: theme.text } },
      },
      config: { responsive: true, displaylogo: false },
    },
    provenance: {
      source_result_ids: [resultId],
      producer_operation_id: 'frontend.mass_spec.chromatogram_peaks_viewer',
      producer_node_id: 'frontend.mass_spec.chromatogram_peaks_viewer',
    },
    fallback: { description: 'Chromatogram peak visualization unavailable.' },
  };
}

export function ChromatogramPeaksViewer({ context }: ViewerComponentProps) {
  const artifact = context.artifact;
  const client = context.pluginApi?.client;
  const [data, setData] = useState<{
    resultId: string;
    queryKey: string;
    filters: MassSpecFilterValues;
    response: ResultQueryResponse<unknown>;
  } | null>(null);
  const [optionValues, setOptionValues] = useState<Record<string, string[]>>({});
  const [selectBy, setSelectBy] = useState<SelectByColumn[]>(DEFAULT_SELECT_BY);
  const [filters, setFilters] = useState<MassSpecFilterValues>({});
  const [pageOffset, setPageOffset] = useState(0);
  const [loadState, setLoadState] = useState<{ key: string; error?: string } | null>(null);
  const [themeRevision, setThemeRevision] = useState(0);
  const resultId = artifact?.result_id ?? '';
  const activeFilters = useMemo(() => Object.entries(filters).filter(([, values]) => values.length), [filters]);
  const queryKey = `${resultId}:${JSON.stringify(activeFilters)}:${pageOffset}`;
  const loading = !loadState || loadState.key !== queryKey;
  const error = loadState?.key === queryKey ? loadState.error : undefined;
  // Keep the previous plot mounted while a new multi-value filter request is
  // in flight so the dropdown can accept several checks without closing.
  const currentData = data?.resultId === resultId ? data.response : null;
  const dataMatchesQuery = data?.resultId === resultId && data.queryKey === queryKey;

  useEffect(() => {
    const observer = new MutationObserver(() => setThemeRevision((current) => current + 1));
    observer.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    return () => observer.disconnect();
  }, []);

  useEffect(() => {
    if (!resultId || !client) return;
    let cancelled = false;
    const loadDistinctOptions = async () => {
      const response = await client.resultQuery(context.sessionId, {
        result_id: resultId,
        mode: 'distinct',
        distinct_columns: FILTER_COLUMNS.map(([column]) => column),
      });
      if (cancelled) return;
      const values: Record<string, string[]> = {};
      for (const [column] of FILTER_COLUMNS) {
        const rawValues = response.distinct?.[column] ?? [];
        values[column] = [...new Set(rawValues.map((value) => formatFilterValue(column, value)))];
      }
      setOptionValues(values);
    };
    void loadDistinctOptions().catch(() => {
      if (!cancelled) setOptionValues({});
    });
    return () => {
      cancelled = true;
    };
  }, [client, context.sessionId, resultId]);

  useEffect(() => {
    if (!resultId || !client) return;
    let cancelled = false;
    const filtersForQuery: ResultQueryFilter[] = activeFilters.map(([column, values]) =>
      buildResultQueryFilter(column, values),
    );
    const loadPeakRows = async () => {
      const response = await client.resultQuery(context.sessionId, {
        result_id: resultId,
        mode: activeFilters.length || pageOffset > 0 ? 'page' : 'sample',
        offset: activeFilters.length ? pageOffset : 0,
        filters: filtersForQuery,
        columns: [
          'analysis',
          'chromatogram_id',
          'chromatogram_index',
          'peak_id',
          'channel',
          'polarity',
          'signal_type',
          'chromatogram_type',
          'precursor_mz',
          'product_mz',
          'rt',
          'rt_start',
          'rt_end',
          'height',
          'raw_height',
          'area',
          'raw_area',
          'baseline_area',
          'width',
          'fwhm',
          'noise',
          'snr',
          'asymmetry',
          'sharpness',
          'number_points',
          'integration_status',
          'integration_algorithm',
          'eic_rt',
          'eic_intensity',
        ],
        // Peak rows already contain bounded per-peak windows. Limit the
        // number of plotted peaks so a large result remains interactive.
        limit: activeFilters.length ? FILTERED_PEAK_QUERY_LIMIT : PEAK_QUERY_LIMIT,
        preserveComplexCells: true,
      });
      if (!cancelled) {
        setData({
          resultId,
          queryKey,
          filters: Object.fromEntries(activeFilters),
          response: { ...response, limit: response.rows.length },
        });
        setLoadState({ key: queryKey });
      }
    };
    const timer = window.setTimeout(() => {
      void loadPeakRows().catch((reason: unknown) => {
        if (!cancelled)
          setLoadState({
            key: queryKey,
            error: reason instanceof Error ? reason.message : 'Unable to load chromatogram peak rows.',
          });
      });
    }, 120);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [activeFilters, client, context.sessionId, pageOffset, queryKey, resultId]);

  const rows = currentData?.rows ?? EMPTY_PEAK_ROWS;
  const displayedFilters = dataMatchesQuery ? filters : (data?.filters ?? filters);
  const visibleRows = useMemo(() => filterRows(rows, displayedFilters), [displayedFilters, rows]);
  const parsedPeaks = useMemo(() => parsePeakRows(visibleRows), [visibleRows]);
  const theme = useMemo(() => getPlotTheme(), [themeRevision]);
  const spec = useMemo(
    () => (parsedPeaks.length ? makePeakSpec(parsedPeaks, resultId, theme, selectBy) : null),
    [parsedPeaks, resultId, selectBy, theme],
  );
  const hasPlotData = Boolean(spec?.payload.data.length);

  if (!artifact || !client) return <div role="alert">Chromatogram peak result data is unavailable.</div>;
  if (loading && !currentData) return <LoadingLogo label="Loading chromatogram peaks…" />;
  return (
    <div className="sf-chromatogram-peaks-viewer">
      <MassSpecFilterToolbar
        selectByColumns={SELECT_BY_COLUMNS}
        filterColumns={FILTER_COLUMNS}
        selectBy={selectBy}
        onSelectByChange={(columns) => setSelectBy(columns as SelectByColumn[])}
        optionValues={optionValues}
        filters={filters}
        onFiltersChange={(nextFilters) => {
          setFilters(nextFilters);
          setPageOffset(0);
        }}
        summary={
          <>
            {currentData && currentData.total_rows > rows.length
              ? activeFilters.length
                ? `showing ${(currentData.offset ?? 0) + 1}–${(currentData.offset ?? 0) + rows.length} of ${currentData.total_rows} peaks`
                : `showing ${rows.length} of ${currentData.total_rows} peaks`
              : `${rows.length} rows`}
            {visibleRows.length !== rows.length ? ` · ${visibleRows.length} selected` : ''}
            {spec ? ` · ${spec.payload.data.length} traces` : ''}
            {currentData && currentData.total_rows > rows.length ? (
              <>
                {' '}
                <button
                  type="button"
                  disabled={(currentData.offset ?? 0) === 0}
                  onClick={() => setPageOffset(Math.max(0, (currentData.offset ?? 0) - FILTERED_PEAK_QUERY_LIMIT))}
                >
                  Previous peaks
                </button>{' '}
                <button
                  type="button"
                  disabled={!currentData.has_more}
                  onClick={() => setPageOffset((currentData.offset ?? 0) + rows.length)}
                >
                  Next peaks
                </button>
              </>
            ) : null}
          </>
        }
      />
      <div className="sf-chromatogram-peaks-viewer-content">
        {error ? (
          <div className="sf-chromatogram-peaks-viewer-state" role="alert">
            {error}
          </div>
        ) : spec && hasPlotData ? (
          <div className="sf-chromatogram-peaks-viewer-plot">
            <VisualizationRenderer spec={spec} />
          </div>
        ) : loading ? null : (
          <div className="sf-chromatogram-peaks-viewer-state">
            {!rows.length
              ? activeFilters.length
                ? 'No chromatogram peak rows match the selected filters.'
                : 'No chromatogram peak rows are available.'
              : 'The selected peak rows do not contain parseable EIC point arrays.'}
          </div>
        )}
        {loading ? (
          <div className="sf-chromatogram-peaks-viewer-loading">
            <LoadingLogo label="Loading chromatogram peaks…" />
          </div>
        ) : null}
      </div>
    </div>
  );
}
