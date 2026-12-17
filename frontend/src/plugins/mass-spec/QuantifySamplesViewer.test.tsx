import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { ResultRecord, streamfindApiClient } from '../../framework/backend/streamfindApiClient';
import type { FrontendPluginApi } from '../../framework/plugins/pluginTypes';
import type { VisualizationSpec } from '../../framework/visualization/visualizationTypes';
import type { ViewerContext } from '../../framework/viewers/viewerTypes';
import { QuantifySamplesViewer } from './QuantifySamplesViewer';

vi.mock('../../framework/visualization/VisualizationRenderer', () => ({
  VisualizationRenderer: ({ spec }: { spec: VisualizationSpec }) => (
    <output data-testid="quantification-plot">{JSON.stringify(spec)}</output>
  ),
}));

const contracts = ['mrm_calibration_models_result', 'mrm_quantification_result'] as const;

const artifacts = contracts.map((contract, index) => ({
  result_id: `quant-${index}`,
  contract_id: contract,
  representation: 'table' as const,
  producer_operation: 'mass_spec.chromatograms.mrm_quantification',
  producer_instance: 'node-5',
  workflow_revision: 1,
  status: 'published' as const,
}));

afterEach(() => cleanup());

describe('QuantifySamplesViewer', () => {
  it('shows standalone sample results and opens the linked paired calibration tables', async () => {
    const points: ResultRecord = { ...artifacts[1], result_id: 'points', contract_id: 'mrm_calibration_observations_result',
      producer_operation: 'mass_spec.chromatograms.mrm_calibration', producer_instance: 'calibration-node', run_id: 'selected-run' };
    const models: ResultRecord = { ...artifacts[0], result_id: 'models', contract_id: 'mrm_calibration_models_result',
      producer_operation: 'mass_spec.chromatograms.mrm_calibration', producer_instance: 'calibration-node', run_id: 'selected-run' };
    const sample: ResultRecord = {
      ...artifacts[1], result_id: 'sample', producer_operation: 'mass_spec.chromatograms.mrm_quantification',
      provenance: { lineage_inputs: [
        { result_id: points.result_id, source_port: points.contract_id, target_port: 'mrm_calibration_observations_result' },
      ] },
    };
    const rows: Record<string, Array<Record<string, unknown>>> = {
      sample: [{ analysis: 'Sample 1', target_id: 'target', role: 'analyte', sample_type: 'unknown',
        peak_rt: 4, final_concentration: 5, concentration_unit: 'µg/L' }],
      points: [{ analysis: 'Reference 1', target_id: 'target',
        normalization: 'none', nominal_concentration: 5, regression_concentration: 5,
        response: 10, residual: 0.2, included: true, concentration_unit: 'µg/L', calibration_id: 'fit-1' }],
      models: [{ target_id: 'target', calibration_id: 'fit-1', model: 'linear', weighting: 'none',
        intercept_mode: 'free', coefficient_0: 0.1, coefficient_1: 2, fit_status: 'ok',
        calibration_acceptance_status: 'accepted' }],
    };
    const resultQuery = vi.fn(async (_sessionId: string, request: { result_id: string; columns?: string[] }) => ({
      rows: rows[request.result_id],
      has_more: false,
    }));
    const client = {
      results: vi.fn().mockResolvedValue([
        sample, points, models,
        { ...points, result_id: 'later-points', run_id: 'later-run' },
        { ...models, result_id: 'later-models', run_id: 'later-run' },
      ]),
      resultQuery,
    } as unknown as streamfindApiClient;
    render(<QuantifySamplesViewer context={{
      sessionId: 'session-1', resultId: sample.result_id, semanticType: sample.contract_id,
      artifact: sample, pluginApi: { client } as FrontendPluginApi,
    }} />);
    expect(await screen.findByText('Sample 1')).toBeInTheDocument();
    expect(screen.getByTestId('quantification-plot').textContent).toContain('Concentration [µg/L]');
    expect(screen.queryByRole('tablist')).not.toBeInTheDocument();
    expect(resultQuery.mock.calls.map(([, request]) => request.result_id).sort()).toEqual(['points', 'sample']);
    fireEvent.click(screen.getByRole('button', { name: 'View calibration' }));
    expect(await screen.findByText('Reference 1')).toBeInTheDocument();
    expect(screen.getByText('linear')).toBeInTheDocument();
    await waitFor(() => expect(screen.getAllByTestId('quantification-plot')).toHaveLength(2));
    const pairedCalibrationPlots = screen.getAllByTestId('quantification-plot').map((plot) => plot.textContent ?? '');
    expect(pairedCalibrationPlots[0]).toContain('Regression concentration (dilution corrected)');
    expect(pairedCalibrationPlots[0]).toContain('Regression concentration (dilution corrected) [µg/L]');
    expect(pairedCalibrationPlots[0]).toContain('Response');
    expect(pairedCalibrationPlots[1]).toContain('Response residual');
    expect(pairedCalibrationPlots.join(' ')).not.toContain('internal-standard corrected');
    expect(resultQuery.mock.calls.slice(2).map(([, request]) => request.result_id).sort()).toEqual(['models', 'points']);
    fireEvent.click(screen.getByRole('button', { name: 'Back to results' }));
    expect(await screen.findByText('Sample 1')).toBeInTheDocument();
  });

  it('loads paired MRM calibration tables and uses the calibration concentration unit', async () => {
    const calibrationRun = 'calibration-run';
    const modelArtifact = {
      ...artifacts[0],
      result_id: 'calibration-models',
      producer_operation: 'mass_spec.chromatograms.mrm_calibration',
      run_id: calibrationRun,
    };
    const pointsArtifact = {
      ...artifacts[0],
      result_id: 'calibration-points',
      contract_id: 'mrm_calibration_observations_result',
      producer_operation: 'mass_spec.chromatograms.mrm_calibration',
      run_id: calibrationRun,
    };
    const calibrationArtifacts = [modelArtifact, pointsArtifact] as ResultRecord[];
    const rows: Record<string, Record<string, string | null>[]> = {
      mrm_calibration_models_result: [
        {
          target_id: 'diclofenac',
          calibration_id: 'calibration-id',
          model: 'quadratic',
          coefficient_0: '1',
          coefficient_1: '2',
          coefficient_2: '0.1',
          r_squared: '0.99',
          fit_status: 'ok',
          monotonicity_status: 'increasing',
          range_min: '1',
          range_max: '10',
        },
      ],
      mrm_quantification_result: [
        {
          analysis: 'cal-1',
          target_id: 'diclofenac',
          role: 'analyte',
          sample_type: 'calibrator',
          concentration_unit: 'µg/L',
          normalization: 'internal_standard',
          nominal_concentration: '5',
          regression_concentration: '5',
          response_ratio: '11',
          included: 'true',
          residual: '0.5',
          status: 'matched',
          eic_rt: '[1,2,3]',
          eic_intensity: '[0,10,0]',
          peak_rt_start: '1.4',
          peak_rt_end: '2.6',
          qualifier_eic_rt: '[1,2,3]',
          qualifier_eic_intensity: '[0,5,0]',
          qualifier_peak_rt_start: '1.5',
          qualifier_peak_rt_end: '2.5',
          internal_standard_eic_rt: '[1,2,3]',
          internal_standard_eic_intensity: '[0,7,0]',
          internal_standard_peak_rt_start: '1.3',
          internal_standard_peak_rt_end: '2.7',
        },
        {
          analysis: 'sample-1',
          target_id: 'diclofenac',
          sample_type: 'unknown',
          peak_rt: '378',
          role: 'analyte',
          nominal_concentration: '10',
          eic_rt: '[377.8,378,378.2]',
          eic_intensity: '[0,100,0]',
          peak_rt_start: '377.9',
          peak_rt_end: '378.1',
          qualifier_eic_rt: '[377.8,378,378.2]',
          qualifier_eic_intensity: '[0,45,0]',
          qualifier_peak_rt_start: '377.9',
          qualifier_peak_rt_end: '378.1',
          internal_standard_eic_rt: '[377.8,378,378.2]',
          internal_standard_eic_intensity: '[0,75,0]',
          internal_standard_peak_rt_start: '377.85',
          internal_standard_peak_rt_end: '378.15',
          chromatogram_index: '20',
          peak_id: '101',
          peak_area: '12345',
          peak_height: '100',
          quantifier_chromatogram_id: 'quantifier-channel',
          qualifier_chromatogram_id: 'qualifier-channel',
          qualifier_chromatogram_index: '21',
          qualifier_peak_id: '102',
          qualifier_peak_rt: '377.99',
          qualifier_peak_area: '5432',
          qualifier_peak_height: '45',
          qualifier_rt_error: '-0.01',
          qualifier_candidate_count: '1',
          response: '12345',
          internal_standard_response: '75',
          qualifier_response: '5432',
          qualifier_ratio: '0.44',
          qualifier_status: 'pass',
          internal_standard_status: 'matched',
          response_ratio: '15',
          final_concentration: '12',
          concentration_unit: 'µg/L',
          accuracy_percent: '130',
          status: 'ok',
          flags: 'above_calibration_range',
        },
        {
          analysis: 'qc-1',
          target_id: 'diclofenac',
          sample_type: 'qc',
          peak_rt: '379',
          role: 'analyte',
          nominal_concentration: '10',
          response_ratio: '14',
          final_concentration: '10',
          concentration_unit: 'µg/L',
          accuracy_percent: '100',
          status: 'ok',
        },
        {
          analysis: 'blank-1',
          target_id: 'diclofenac',
          sample_type: 'blank',
          peak_rt: '380',
          role: 'analyte',
          response_ratio: '0',
          final_concentration: '0',
          concentration_unit: 'µg/L',
          status: 'ok',
        },
        {
          analysis: 'sample-2',
          target_id: 'sulfamethoxazol',
          sample_type: 'unknown',
          peak_rt: '176',
          role: 'analyte',
          response_ratio: '8',
          final_concentration: '6',
          concentration_unit: 'µg/L',
          status: 'ok',
        },
        {
          analysis: 'sample-1',
          target_id: 'diclofenac_d4',
          role: 'internal_standard',
          sample_type: 'unknown',
          eic_rt: '[1,2,3]',
          eic_intensity: '[0,8,0]',
        },
      ],
    };
    const resultQuery = vi.fn(async (_sessionId: string, request: { result_id: string; columns?: string[] }) => {
      const artifact = calibrationArtifacts.find((candidate) => candidate.result_id === request.result_id);
      const contract = artifact?.contract_id ?? 'mrm_quantification_result';
      const resultRows = contract === 'mrm_calibration_observations_result'
        ? rows.mrm_quantification_result
            .filter((row) => row.sample_type === 'calibrator')
            .map((row) => ({ ...row, calibration_id: 'calibration-id' }))
        : rows[contract];
      return {
        result_id: request.result_id,
        columns: [],
        rows: resultRows,
        offset: 0,
        limit: 10000,
        total_rows: resultRows.length,
        returned_rows: resultRows.length,
        mode: 'page' as const,
        has_more: false,
      };
    });
    const client = {
      results: vi.fn().mockResolvedValue(calibrationArtifacts),
      currentResults: vi.fn().mockResolvedValue(calibrationArtifacts),
      resultQuery,
    } as unknown as streamfindApiClient;
    const context: ViewerContext = {
      sessionId: 'session-1',
      resultId: modelArtifact.result_id,
      semanticType: 'mrm_calibration_models_result',
      artifact: modelArtifact,
      pluginApi: { client } as FrontendPluginApi,
    };

    render(<QuantifySamplesViewer context={context} />);

    await waitFor(() => expect(screen.getAllByTestId('quantification-plot')).toHaveLength(2));
    expect(screen.getByText('1 models · 1 quantification rows')).toBeInTheDocument();
    expect(resultQuery.mock.calls.map(([, request]) => request.result_id).sort()).toEqual(['calibration-models', 'calibration-points']);
    expect(screen.getAllByRole('columnheader', { name: 'target_id' }).length).toBeGreaterThan(0);
    expect(screen.getByRole('columnheader', { name: 'concentration_unit' })).toBeInTheDocument();
    expect(screen.queryByRole('columnheader', { name: 'Target ID' })).not.toBeInTheDocument();
    expect(resultQuery.mock.calls.some(([, request]) => request.columns?.includes('concentration_unit'))).toBe(true);
    expect(screen.queryByText('Calibration models')).not.toBeInTheDocument();
    expect(screen.getAllByTestId('quantification-plot')[1].textContent?.toLowerCase()).toContain('residual');
    const calibrationPlot = screen.getAllByTestId('quantification-plot')[0].textContent ?? '';
    expect(calibrationPlot).toContain('Regression concentration (dilution corrected)');
    expect(calibrationPlot).toContain('Regression concentration (dilution corrected) [µg/L]');
    expect(calibrationPlot).toContain('Response /<br>internal-standard ratio');
    expect(screen.getAllByTestId('quantification-plot')[1].textContent).toContain('Response ratio residual');
    expect(calibrationPlot).toContain('quadratic fit');
    expect(calibrationPlot).toContain('"name":"diclofenac"');
    expect(calibrationPlot).not.toContain('"name":"diclofenac raw"');
    expect(calibrationPlot).not.toContain('"name":"diclofenac excluded"');
    expect(calibrationPlot).not.toContain('"name":"diclofenac quadratic fit"');
  });
});
