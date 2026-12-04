import { describe, expect, it } from 'vitest';
import {
  nodePorts,
  parameterTypeKey,
  portMatchesParameter,
  portMatchesPort,
  portTypeKey,
  schemaShape,
  typeClass,
  typeIcon,
} from './portModel';

describe('workflow port model', () => {
  it('normalizes backend ports and derives stable type metadata', () => {
    const capability = {
      canvas: { input_ports: [{ id: 'input', label: 'Input table', schema: { type: 'table' } }] },
      outputs: [{ id: 'output', label: 'Output value', schema: { type: 'number' } }],
    } as never;
    const ports = nodePorts(capability);
    expect(ports.inputs[0]).toMatchObject({ id: 'input', label: 'Input table' });
    expect(ports.outputs[0]).toMatchObject({ id: 'output', label: 'Output value' });
    expect(ports.inputs[0].typeKey).toBe('table');
    expect(ports.outputs[0].typeKey).toBe('number');
    expect(parameterTypeKey({ schema: { type: 'array', items: { type: 'string' } } } as never)).toBe('array<string>');
  });

  it('keeps schema shapes deterministic and maps type styling', () => {
    expect(schemaShape({ type: 'object', properties: { b: { type: 'string' }, a: { type: 'number' } } })).toContain(
      '"a"',
    );
    expect(typeClass('table')).toBe('sf-port-type-table');
    expect(typeIcon('double')).toBe('fa-solid fa-hashtag');
    expect(portTypeKey({ id: 'value', label: 'Value', typeKey: 'unknown' })).toBe('unknown');
  });

  it('treats json schemas as structured values while displaying the semantic json type', () => {
    const port = {
      id: 'jsonResult',
      label: 'JSON result',
      schema: { type: 'json', properties: { value: { type: 'string' } } },
    } as never;
    expect(nodePorts({ outputs: [port] } as never).outputs[0].typeKey).toBe('structured_value');
    expect(parameterTypeKey({ schema: { type: 'json', properties: { value: { type: 'string' } } } } as never)).toBe('json');
  });

  it('preserves top-level output_ports returned by the capability endpoint', () => {
    const ports = nodePorts({ output_ports: [{ id: 'result', label: 'result', direction: 'output' }] } as never);
    expect(ports.outputs.map((port) => port.id)).toEqual(['result']);
  });

  it('allows persisted table outputs to connect to table parameters', () => {
    expect(
      portMatchesParameter(
        {
          id: 'targets_table',
          label: 'Targets',
          schema: {
            type: 'table',
            properties: { mass: { type: 'array', items: { type: 'number' } } },
          },
          typeKey: 'table:targets_table',
        },
        {
          name: 'targets',
          schema: {
            type: 'table',
            additionalProperties: false,
            properties: { mass: { type: 'array', items: { type: 'number' } } },
          },
        },
      ),
    ).toBe(true);
  });

  it('allows specific table outputs to connect to the generic table input', () => {
    expect(
      portMatchesPort(
        {
          id: 'analyses_table',
          label: 'Analyses',
          semanticContract: 'analyses_table',
          schema: { type: 'table' },
          typeKey: 'table:analyses_table',
        },
        {
          id: 'table_input',
          label: 'Table',
          semanticContract: 'table',
          schema: { type: 'table' },
          typeKey: 'table:table',
        },
      ),
    ).toBe(true);
  });

  it('keeps optional input ports when capability shapes expose both input arrays', () => {
    const ports = nodePorts({
      inputs: [{ id: 'analyses_table', direction: 'input', optional: false }],
      input_ports: [
        { id: 'analyses_table', direction: 'input', optional: false },
        { id: 'spectra_headers_table', direction: 'input', optional: true },
      ],
    } as never);
    expect(ports.inputs.map((port) => port.id)).toEqual(['analyses_table', 'spectra_headers_table']);
    expect(ports.inputs[1].required).toBe(false);
  });
});
