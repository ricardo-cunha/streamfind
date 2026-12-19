import { cleanup, fireEvent, render, screen, waitFor } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { ResultRecord } from '../../../framework/backend/streamfindApiClient';
import { isNumericVector, NumericArrayPlotViewer, plotPoints } from './NumericArrayPlotViewer';

const renderSpec = vi.fn();
afterEach(cleanup);
vi.mock('../../../framework/visualization/VisualizationRenderer', () => ({
  VisualizationRenderer: ({ spec }: { spec: unknown }) => { renderSpec(spec); return <div>Plot</div>; },
}));

function result(id: string, port: string): ResultRecord {
  return { result_id: id, contract_id: port, output_port: port, representation: 'json',
    artifact: { shape: 'array', element_type: 'float64', dimensions: [3], layout: 'row_major' },
    producer_operation: 'streamfind.converters.table_xy_to_arrays', producer_instance: '2', run_id: 'run',
    workflow_revision: 1, status: 'published' };
}

describe('numeric array plot', () => {
  it('rejects mismatched arrays and skips missing values together', () => {
    expect(plotPoints([1], [1, 2])).toBeNull();
    expect(plotPoints([1, 2, 3], [4, null, 6])).toEqual({ x: [1, 3], y: [4, 6], sampled: false });
    expect(isNumericVector({ ...result('a', 'x_values'), artifact: { shape: 'array', dimensions: [2, 3], element_type: 'float64' } })).toBe(false);
  });

  it('pairs sibling outputs and changes axes and plot mode', async () => {
    const x = result('x', 'x_values'), y = result('y', 'y_values'), rows = result('rows', 'source_rows');
    const client = { currentResults: vi.fn().mockResolvedValue([x, y, rows]),
      resultPayload: vi.fn(async (_session: string, id: string) => id === 'x' ? [1, 2, 3] : [4, 5, 6]) };
    render(<NumericArrayPlotViewer context={{ sessionId: 's', resultId: 'x', semanticType: 'x_values', artifact: x,
      pluginApi: { client } as never }} />);
    await screen.findByText('Plot');
    await waitFor(() => expect((screen.getByLabelText('Y axis') as HTMLSelectElement).options).toHaveLength(3));
    expect((screen.getByLabelText('X axis') as HTMLSelectElement).value).toBe('x');
    expect((screen.getByLabelText('Y axis') as HTMLSelectElement).value).toBe('y');
    fireEvent.change(screen.getByLabelText('Plot type'), { target: { value: 'markers' } });
    await waitFor(() => expect(renderSpec.mock.lastCall?.[0].payload.data[0].mode).toBe('markers'));
    fireEvent.change(screen.getByLabelText('X axis'), { target: { value: 'y' } });
    await waitFor(() => expect(renderSpec.mock.lastCall?.[0].payload.data[0].x).toEqual([4, 5, 6]));
  });

  it('uses the canvas node number and output label in selectors and axes', async () => {
    const grid = result('grid', 'grid'), values = result('values', 'values');
    const client = { currentResults: vi.fn().mockResolvedValue([grid, values]),
      resultPayload: vi.fn().mockResolvedValue([1, 2, 3]) };
    render(<NumericArrayPlotViewer context={{ sessionId: 's', resultId: 'grid', semanticType: 'real_array',
      artifact: grid, resultLabels: { grid: '13 Common grid', values: '14 Interpolated values' },
      pluginApi: { client } as never }} />);
    await waitFor(() => expect(screen.getAllByText('13 Common grid', { selector: 'option' })).toHaveLength(2));
    expect(screen.getAllByText('14 Interpolated values', { selector: 'option' })).toHaveLength(2);
    await waitFor(() => expect(renderSpec.mock.lastCall?.[0].payload.layout.xaxis.title.text).toBe('13 Common grid'));
  });

  it('follows rerun outputs while retaining the selected axes and plot mode', async () => {
    const x = result('x', 'x_values'), y = result('y', 'y_values');
    const nextX = result('next-x', 'x_values'), nextY = result('next-y', 'y_values');
    const client = { resultPayload: vi.fn(async (_: string, id: string) =>
      id === 'next-x' ? [10, 20, 30] : id === 'next-y' ? [7, 8, 9] : [1, 2, 3]) };
    const context = { sessionId: 's', resultId: 'x', semanticType: 'x_values', artifact: x,
      currentResults: [x, y], pluginApi: { client } as never };
    const { rerender } = render(<NumericArrayPlotViewer context={context} />);
    await screen.findByText('Plot');
    fireEvent.change(screen.getByLabelText('Plot type'), { target: { value: 'markers' } });
    fireEvent.change(screen.getByLabelText('X axis'), { target: { value: 'y' } });
    rerender(<NumericArrayPlotViewer context={{ ...context, artifact: nextX, resultId: 'next-x', currentResults: [nextX, nextY] }} />);
    await waitFor(() => expect((screen.getByLabelText('X axis') as HTMLSelectElement).value).toBe('next-y'));
    expect((screen.getByLabelText('Y axis') as HTMLSelectElement).value).toBe('next-y');
    expect((screen.getByLabelText('Plot type') as HTMLSelectElement).value).toBe('markers');
    await waitFor(() => expect(renderSpec.mock.lastCall?.[0].payload.data[0].x).toEqual([7, 8, 9]));
  });

  it('keeps independently selected grid and baseline sources through clearing and rerunning', async () => {
    const grid = { ...result('grid-1', 'grid'), producer_instance: '13' };
    const baseline = { ...result('baseline-1', 'baseline'), producer_instance: '20' };
    const nextGrid = { ...grid, result_id: 'grid-2' };
    const nextBaseline = { ...baseline, result_id: 'baseline-2' };
    const other = { ...result('other', 'values'), producer_instance: '21' };
    const client = { resultPayload: vi.fn(async (_: string, id: string) =>
      id === 'baseline-2' ? [4, 5, 6] : [1, 2, 3]) };
    const context = { sessionId: 's', resultId: grid.result_id, semanticType: 'real_array', artifact: grid,
      currentResults: [grid, baseline, other], pluginApi: { client } as never };
    const { rerender } = render(<NumericArrayPlotViewer context={context} />);
    await screen.findByText('Plot');
    fireEvent.change(screen.getByLabelText('X axis'), { target: { value: 'grid-1' } });
    fireEvent.change(screen.getByLabelText('Y axis'), { target: { value: 'baseline-1' } });
    fireEvent.change(screen.getByLabelText('Plot type'), { target: { value: 'markers' } });
    rerender(<NumericArrayPlotViewer context={{ ...context, currentResults: [grid, other] }} />);
    await screen.findByText('Waiting for selected results…');
    expect((screen.getByLabelText('Plot type') as HTMLSelectElement).value).toBe('markers');
    rerender(<NumericArrayPlotViewer context={{ ...context, artifact: nextGrid, resultId: 'grid-2',
      currentResults: [nextGrid, nextBaseline, other] }} />);
    await waitFor(() => expect((screen.getByLabelText('Y axis') as HTMLSelectElement).value).toBe('baseline-2'));
    expect((screen.getByLabelText('X axis') as HTMLSelectElement).value).toBe('grid-2');
    expect((screen.getByLabelText('Plot type') as HTMLSelectElement).value).toBe('markers');
    await waitFor(() => expect(renderSpec.mock.lastCall?.[0].payload.data[0].y).toEqual([4, 5, 6]));
  });
});

