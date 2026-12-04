import { describe, expect, it } from 'vitest';
import type { BackendCapability, CapabilityParameter } from '../../framework/backend/protocol';
import {
  defaultParameters,
  isFileListParameter,
  isJsonParameter,
  isSimplePathParameter,
  isPathListParameter,
  normalizeInlineTableRows,
  parameterInputValue,
  scalarInputValue,
  schemaTypeLabel,
  schemaPropertyOrder,
  uiParameters,
  validateJsonValue,
  wireTableToRows,
  wireParameters,
} from './parameterModel';

const numberParameter: CapabilityParameter = {
  name: 'threshold',
  label: 'Threshold',
  description: '',
  schema: { type: 'number' },
};

describe('workflow parameter model', () => {
  it('derives defaults and scalar input values from backend schemas', () => {
    const capability = { parameters: [numberParameter] } as BackendCapability;
    expect(defaultParameters(capability)).toEqual({ threshold: null });
    expect(scalarInputValue(numberParameter, '2.5')).toBe(2.5);
    expect(scalarInputValue(numberParameter, '')).toBeNull();
    expect(parameterInputValue({ ...numberParameter, default: 0 }, undefined)).toBe('0');
    expect(parameterInputValue({ ...numberParameter, default: 0 }, null)).toBe('');
    expect(parameterInputValue({ ...numberParameter, default: 0 }, 2.5)).toBe('2.5');
  });

  it('uses the json type for structured parameter editing and validation', () => {
    const parameter: CapabilityParameter = {
      ...numberParameter,
      schema: { type: 'json', properties: { label: { type: 'string' } }, required: ['label'] },
    };
    expect(defaultParameters({ parameters: [parameter] } as BackendCapability)).toEqual({ threshold: {} });
    expect(isJsonParameter(parameter)).toBe(true);
    expect(validateJsonValue({ label: 'sample' }, parameter.schema)).toBeNull();
    expect(validateJsonValue({}, parameter.schema)).toContain('Invalid json');
  });

  it('formats nested schema labels and identifies path/json parameters', () => {
    expect(schemaTypeLabel({ type: 'array', items: { type: 'string' } })).toBe('array<string>');
    const pathParameter: CapabilityParameter = {
      ...numberParameter,
      schema: { type: 'array', items: { type: 'path', extensions: ['mzML'] } },
    };
    expect(isFileListParameter(pathParameter)).toBe(false);
    expect(isPathListParameter(pathParameter)).toBe(true);
    expect(isJsonParameter(pathParameter)).toBe(true);
    const stringPathListParameter: CapabilityParameter = {
      ...numberParameter,
      schema: { type: 'array', items: { type: 'string' } },
      extensions: ['asc', 'sif', 'txt', 'wip', 'smf'],
    };
    expect(isSimplePathParameter(stringPathListParameter)).toBe(true);
    expect(isFileListParameter(stringPathListParameter)).toBe(false);
    expect(isPathListParameter(stringPathListParameter)).toBe(true);
    expect(isJsonParameter(stringPathListParameter)).toBe(true);
    const csv_path_parameter: CapabilityParameter = {
      ...numberParameter,
      schema: { type: 'string', extensions: ['.csv'] },
      extensions: ['.csv'],
    };
    expect(isSimplePathParameter(csv_path_parameter)).toBe(true);
    expect(isPathListParameter(csv_path_parameter)).toBe(true);
    expect(isJsonParameter(csv_path_parameter)).toBe(false);
  });

  it('normalizes persisted table values for the workflow editor', () => {
    expect(wireTableToRows({ columns: [{ name: 'mz', values: [100, 200] }] })).toEqual([{ mz: 100 }, { mz: 200 }]);
    expect(uiParameters(undefined, { value: 1 })).toEqual({ value: 1 });
    expect(
      wireParameters({ parameters: [{ name: 'known', schema: { type: 'string' } }] } as never, {
        known: 'value',
        stale: 'ignored',
      }),
    ).toEqual({ known: 'value' });
    expect(
      wireParameters({ parameters: [{ name: 'min_sn', schema: { type: 'real' } }] } as never, { min_sn: '' }),
    ).toEqual({});
    expect(
      wireParameters({ parameters: [{ name: 'threshold', schema: { type: 'real' } }] } as never, {
        threshold: '250.125',
      }),
    ).toEqual({ threshold: 250.125 });
    expect(
      wireParameters({ parameters: [{ name: 'threshold', schema: { type: 'real' } }] } as never, {
        threshold: '250.',
      }),
    ).toEqual({ threshold: 250 });
    expect(
      wireParameters({ parameters: [{ name: 'threshold', schema: { type: 'real' } }] } as never, {
        threshold: '250e',
      }),
    ).toEqual({ threshold: '250e' });
    expect(schemaPropertyOrder({ properties: { b: {}, a: {} }, 'x-streamfind-property-order': ['a'] })).toEqual([
      'a',
      'b',
    ]);
  });

  it('validates constrained values against the declared options', () => {
    const schema = { type: 'string', enum: ['internal_standards', 'obi_warp'] };
    expect(validateJsonValue('internal_standards', schema)).toBeNull();
    expect(validateJsonValue('other', schema)).toContain('declared options');
  });

  it('accepts blank optional numeric cells in target table rows', () => {
    const parameter = {
      name: 'targets',
      label: 'Targets',
      description: '',
      schema: {
        type: 'table',
        properties: { mass: { type: 'number' }, mz: { type: 'number' }, name: { type: 'string' } },
      },
    } as CapabilityParameter;
    const rows = [{ mass: 211.140891, mz: '', name: '' }];
    const normalized = normalizeInlineTableRows(parameter, rows);
    expect(normalized).toEqual([{ mass: 211.140891, mz: null, name: '' }]);
    expect(validateJsonValue(normalized, parameter.schema)).toBeNull();
  });
});
