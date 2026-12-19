import { cleanup, render, screen } from '@testing-library/react';
import { useState } from 'react';
import { afterEach, expect, it, vi } from 'vitest';
import { RetainedVisualization } from './RetainedVisualization';
import type { VisualizationSpec } from './visualizationTypes';

vi.mock('./VisualizationRenderer', () => ({
  VisualizationRenderer: ({ spec }: { spec: VisualizationSpec }) => {
    const [instance] = useState(() => Math.random());
    return <div data-testid="plot">{instance}:{spec.title}</div>;
  },
}));
afterEach(cleanup);

it('keeps the renderer mounted while a result is unavailable and updates its data', () => {
  const first = { title: 'first' } as VisualizationSpec;
  const next = { title: 'next' } as VisualizationSpec;
  const { rerender } = render(<RetainedVisualization spec={first} className="plot" />);
  const original = screen.getByTestId('plot');
  rerender(<RetainedVisualization spec={null} className="plot" />);
  expect(screen.getByTestId('plot')).toBe(original);
  expect(original.parentElement?.getAttribute('aria-hidden')).toBe('true');
  rerender(<RetainedVisualization spec={next} className="plot" />);
  expect(screen.getByTestId('plot')).toBe(original);
  expect(original.textContent).toContain('next');
});
