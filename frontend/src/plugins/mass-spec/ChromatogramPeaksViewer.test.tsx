import { cleanup, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { ResultRecord, streamfindApiClient } from '../../framework/backend/streamfindApiClient';
import type { FrontendPluginApi } from '../../framework/plugins/pluginTypes';
import type { VisualizationSpec } from '../../framework/visualization/visualizationTypes';
import type { ViewerContext } from '../../framework/viewers/viewerTypes';
import { ChromatogramPeaksViewer } from './ChromatogramPeaksViewer';

vi.mock('../../framework/visualization/VisualizationRenderer', () => ({
  VisualizationRenderer: ({ spec }: { spec: VisualizationSpec }) => (
    <output data-testid="peak-plot">{JSON.stringify(spec)}</output>
  ),
}));

const artifact: ResultRecord = {
  result_id: 'peaks-1',
  contract_id: 'chromatogram_peaks_table',
  representation: 'table',
  producer_operation: 'mass_spec.chromatograms.find_chromatogram_peaks',
  producer_instance: 'node-3',
  workflow_revision: 1,
  status: 'published',
};

const row = {
  analysis: 'sample-1',
  chromatogram_id: 'SRM SIC Q1=81 Q3=46 name=NDMA-d6',
  chromatogram_index: '0',
  peak_id: '1',
  channel: 'NDMA-d6',
  polarity: '1',
  signal_type: 'SRM',
  chromatogram_type: 'SIC',
  precursor_mz: '81',
  product_mz: '46',
  wavelength_nm: '254.1',
  rt: '5',
  rt_start: '4',
  rt_end: '7',
  height: '100',
  raw_height: '110',
  area: '200',
  raw_area: '200',
  baseline_area: '0',
  width: '3',
  fwhm: '2',
  noise: '5',
  snr: '20',
  asymmetry: '1.2',
  sharpness: '10',
  number_points: '4',
  integration_status: 'integrated',
  integration_algorithm: 'trapezoid',
  eic_rt: JSON.stringify([4, 5, 6, 7]),
  eic_intensity: JSON.stringify([10, 110, 5, 40]),
};

afterEach(() => cleanup());

describe('ChromatogramPeaksViewer', () => {
  it('queries the peak-table schema and batches independent EIC fill paths per chromatogram', async () => {
    const secondRow = {
      ...row,
      peak_id: '2',
      rt: '8',
      rt_start: '7',
      rt_end: '10',
      eic_rt: JSON.stringify([7, 8, 9, 10]),
      eic_intensity: JSON.stringify([40, 90, 5, 30]),
    };
    const resultQuery = vi.fn().mockResolvedValue({
      result_id: 'peaks-1',
      columns: [],
      rows: [row, secondRow],
      offset: 0,
      limit: 2,
      total_rows: 2,
      returned_rows: 2,
      mode: 'sample',
      has_more: false,
    });
    const client = { resultQuery } as unknown as streamfindApiClient;
    const context: ViewerContext = {
      sessionId: 'session-1',
      resultId: 'peaks-1',
      semanticType: 'chromatogram_peaks_table',
      artifact,
      pluginApi: { client } as FrontendPluginApi,
    };

    render(<ChromatogramPeaksViewer context={context} />);

    await waitFor(() => expect(screen.getByTestId('peak-plot')).toBeInTheDocument());
    const request = resultQuery.mock.calls.find(([, value]) => value.mode === 'sample')?.[1];
    expect(request.columns).not.toContain('name');
    expect(request.columns).not.toContain('eic_raw_intensity');
    expect(request.columns).not.toContain('eic_baseline');
    expect(request.columns).toEqual(
      expect.arrayContaining([
        'chromatogram_id',
        'precursor_mz',
        'product_mz',
        'noise',
        'snr',
        'width',
        'fwhm',
        'asymmetry',
        'sharpness',
        'raw_height',
        'number_points',
        'integration_status',
        'integration_algorithm',
        'eic_rt',
      ]),
    );
    const spec = JSON.parse(screen.getByTestId('peak-plot').textContent ?? '') as VisualizationSpec;
    const lineHovertemplate = String((spec.payload.data[1] as { hovertemplate?: unknown }).hovertemplate);
    const peakHovertemplate = String((spec.payload.data[2] as { hovertemplate?: unknown }).hovertemplate);
    for (const hovertemplate of [lineHovertemplate, peakHovertemplate]) {
      expect(hovertemplate).not.toContain(row.chromatogram_id);
      expect(hovertemplate).toContain('%{customdata[23]}');
      expect(hovertemplate).toContain('Peak apex RT:');
      expect(hovertemplate).toContain('Integration boundaries:');
      expect(hovertemplate).toContain('Cursor RT:');
      expect(hovertemplate).toContain('Raw height:');
      expect(hovertemplate).toContain('Net area:');
      expect(hovertemplate).toContain('FWHM:');
      expect(hovertemplate).toContain('Integration:');
      expect(hovertemplate).toContain('S/N:');
      expect(hovertemplate).toContain('<extra></extra>');
    }
    expect(spec.payload.data[2]).toMatchObject({
      customdata: expect.arrayContaining([expect.arrayContaining(['sample-1', '81', '46'])]),
    });
    expect(spec.payload.data[0]).toMatchObject({
      type: 'scatter',
      fill: 'toself',
      x: [4, 5, 6, 7, 7, 6, 5, 4, null, 7, 8, 9, 10, 10, 9, 8, 7, null],
      y: [10, 110, 5, 40, 40, 5, 20, 10, null, 40, 90, 5, 30, 30, 5, 36.666666666666664, 40, null],
    });
    expect(spec.payload.data.filter((trace) => trace.fill === 'toself')).toHaveLength(1);
    expect(spec.payload.data[1]).toMatchObject({
      type: 'scattergl',
      x: [4, 5, 6, 7, 8, 9, 10],
      y: [10, 110, 5, 40, 90, 5, 30],
    });
    expect(screen.getByTestId('peak-plot').textContent).toMatch(/"fillcolor":"rgba\(/);
  });

  it('assigns a cursor to its containing integration window rather than the nearest apex', async () => {
    const paddedRt = JSON.stringify([197, 198, 199, 200, 201, 202, 203, 204, 205, 206, 210, 212]);
    const paddedIntensity = JSON.stringify([0, 5, 100, 10, 8, 70, 6, 0, 0, 0, 3, 60]);
    const firstPeak = {
      ...row,
      peak_id: '241',
      rt: '199',
      rt_start: '198',
      rt_end: '204',
      height: '100',
      eic_rt: paddedRt,
      eic_intensity: paddedIntensity,
    };
    const secondPeak = {
      ...row,
      peak_id: '242',
      rt: '212',
      rt_start: '210.5',
      rt_end: '216.6',
      height: '70',
      eic_rt: paddedRt,
      eic_intensity: paddedIntensity,
    };
    const resultQuery = vi.fn().mockResolvedValue({
      result_id: 'peaks-1',
      columns: [],
      rows: [firstPeak, secondPeak],
      offset: 0,
      limit: 2,
      total_rows: 2,
      returned_rows: 2,
      mode: 'sample',
      has_more: false,
    });
    const client = { resultQuery } as unknown as streamfindApiClient;
    const context: ViewerContext = {
      sessionId: 'session-1',
      resultId: 'peaks-1',
      semanticType: 'chromatogram_peaks_table',
      artifact,
      pluginApi: { client } as FrontendPluginApi,
    };

    render(<ChromatogramPeaksViewer context={context} />);

    await waitFor(() => expect(screen.getByTestId('peak-plot')).toBeInTheDocument());
    const spec = JSON.parse(screen.getByTestId('peak-plot').textContent ?? '') as VisualizationSpec;
    const line = spec.payload.data.find((trace) => trace.type === 'scattergl' && trace.mode === 'lines') as unknown as {
      x: Array<number | null>;
      customdata: Array<string[] | null>;
    };
    expect(line.x).toEqual([197, 198, 199, 200, 201, 202, 203, 204, 205, 206, null, 210, 212]);
    expect(line.customdata[5]?.[5]).toBe('241');
    expect(line.customdata[5]?.[6]).toBe('199');
    expect(line.customdata[5]?.[7]).toBe('198');
    expect(line.customdata[5]?.[8]).toBe('204');
    expect(line.customdata[5]?.[23]).toBe('Peak ID 241');
    expect(line.customdata[0]?.[5]).toBe('—');
    expect(line.customdata[0]?.[18]).toBe('outside peak integration boundaries');
    expect(line.customdata[0]?.[23]).toBe('Trace context (outside integration boundaries)');
    expect(line.customdata[8]?.[23]).toBe('Trace context (outside integration boundaries)');
  });

  it('breaks chromatogram lines between disjoint padded EIC windows', async () => {
    const laterPeak = {
      ...row,
      peak_id: '2',
      rt: '21',
      rt_start: '20',
      rt_end: '22',
      eic_rt: JSON.stringify([20, 21, 22]),
      eic_intensity: JSON.stringify([0, 60, 0]),
    };
    const resultQuery = vi.fn().mockResolvedValue({
      result_id: 'peaks-1',
      columns: [],
      rows: [row, laterPeak],
      offset: 0,
      limit: 2,
      total_rows: 2,
      returned_rows: 2,
      mode: 'sample',
      has_more: false,
    });
    const client = { resultQuery } as unknown as streamfindApiClient;
    const context: ViewerContext = {
      sessionId: 'session-1',
      resultId: 'peaks-1',
      semanticType: 'chromatogram_peaks_table',
      artifact,
      pluginApi: { client } as FrontendPluginApi,
    };

    render(<ChromatogramPeaksViewer context={context} />);

    await waitFor(() => expect(screen.getByTestId('peak-plot')).toBeInTheDocument());
    const spec = JSON.parse(screen.getByTestId('peak-plot').textContent ?? '') as VisualizationSpec;
    const line = spec.payload.data[1] as unknown as {
      x: Array<number | null>;
      y: Array<number | null>;
      customdata: Array<string[] | null>;
    };
    expect(line.x).toEqual([4, 5, 6, 7, null, 20, 21, 22]);
    expect(line.y[4]).toBeNull();
    expect(line.customdata[4]).toBeNull();
  });
});
