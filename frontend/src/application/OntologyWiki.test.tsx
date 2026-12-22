import { cleanup, fireEvent, render, screen, within } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { ServiceCapabilities } from '../framework/backend/protocol';
import { OntologyWiki } from './App';

afterEach(cleanup);

const operationClass = 'https://streamfind.dev/vocabulary#operation';
const variableClass = 'https://streamfind.dev/vocabulary#variable';
const resultId = 'https://streamfind.dev/catalogue/core#series';
const capabilities = {
  protocol_version: '1',
  endpoints: [],
  ontology_terms: [
    { resource_id: operationClass, plugin: 'core', kind: 'class', label: 'Operation', definition: 'A workflow capability.', types: [], parents: [], domains: [], ranges: [] },
    { resource_id: variableClass, plugin: 'core', kind: 'class', label: 'Variable', definition: 'Reads or writes workflow state.', types: [], parents: [operationClass], domains: [], ranges: [] },
    { resource_id: resultId, asset_id: 'core.series', plugin: 'core', kind: 'result', label: 'Series', definition: 'A numeric series.', types: [], parents: [], domains: [], ranges: [], schema: { type: 'array', items: { type: 'number' } } },
  ],
  operations: [{
    kind: 'operation', asset_id: 'core.get', canonical_id: 'core.get', plugin: 'core',
    label: 'Get series', definition: 'Read a series.', operation_class: variableClass,
    variable_action: 'get', parameters: [], effects: {}, interface: {}, result: {},
    output_ports: [{ id: 'value', label: 'Series', resource_id: resultId, asset_id: 'core.series',
      description: 'A numeric series.', direction: 'output', schema: { type: 'array', items: { type: 'number' } } }],
  }],
} as ServiceCapabilities;

describe('ontology wiki', () => {
  it('filters operations by semantic class and includes subclasses by default', () => {
    render(<OntologyWiki capabilities={capabilities} onClose={vi.fn()} />);
    const index = screen.getByRole('complementary');
    fireEvent.click(screen.getByRole('button', { name: 'Filter by semantic class' }));
    const filter = screen.getByLabelText('Semantic class');
    expect(within(filter).getByRole('option', { name: 'Operation' })).toBeTruthy();
    expect(within(filter).getByRole('option', { name: 'Variable' })).toBeTruthy();
    fireEvent.change(filter, { target: { value: operationClass } });
    expect(within(index).getByRole('button', { name: /Get series/ })).toBeTruthy();
    expect(within(index).queryByRole('button', { name: /A numeric series/ })).toBeNull();
    fireEvent.click(screen.getByLabelText('Include subclasses'));
    expect(within(index).queryByRole('button', { name: /Get series/ })).toBeNull();
    fireEvent.change(filter, { target: { value: variableClass } });
    expect(within(index).getByRole('button', { name: /Get series/ })).toBeTruthy();
    fireEvent.change(screen.getByLabelText('Search semantic assets'), { target: { value: 'core get series' } });
    expect(within(index).getByRole('button', { name: /Get series/ })).toBeTruthy();
    fireEvent.click(screen.getByRole('button', { name: 'Clear filter' }));
    expect((filter as HTMLSelectElement).value).toBe('');
  });

  it('navigates operation subclasses and declared result descriptions', () => {
    render(<OntologyWiki capabilities={capabilities} initialTerm={operationClass} onClose={vi.fn()} />);
    const article = screen.getByRole('article');
    expect(within(article).getByText('Subclasses')).toBeTruthy();
    fireEvent.click(within(article).getByRole('button', { name: 'Variable' }));
    expect(within(article).getByText('Reads or writes workflow state.')).toBeTruthy();
    fireEvent.click(within(article).getByRole('button', { name: 'Get series' }));
    expect(within(article).getByText('Variable action · get')).toBeTruthy();
    fireEvent.click(within(article).getByRole('button', { name: 'Series' }));
    expect(within(article).getByText('A numeric series.')).toBeTruthy();
    expect(within(article).getByText('Type · array<number>')).toBeTruthy();
  });
});
