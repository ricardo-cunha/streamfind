import { describe, expect, it } from 'vitest';
import { refreshNumericFilterDefaults } from './refreshSettings';

describe('refreshing viewer filter defaults', () => {
  it('updates untouched bounds and preserves user-edited bounds independently', () => {
    const previous = { mass: { min: '1', max: '10' }, rt: { min: '2', max: '20' } };
    const current = { ...previous, mass: { min: '4', max: '10' } };
    const next = { mass: { min: '2', max: '12' }, rt: { min: '3', max: '25' } };
    expect(refreshNumericFilterDefaults(current, previous, next)).toEqual({
      mass: { min: '4', max: '12' }, rt: { min: '3', max: '25' },
    });
  });
});
