import { describe, expect, it } from 'vitest';
import {
  connectionTypeClass,
  connectedInputPortPresentation,
  nodePorts,
  parameterTypeKey,
  portMatchesParameter,
  portMatchesPort,
  portTypeKey,
  schemaShape,
  typeClass,
  typeIcon,
  workflowOutputContext,
  outputPortPresentation,
  visualPortTypeKey,
} from './portModel';

describe('workflow port model', () => {
  it('uses the single data output label when execution pins are present', () => {
    const capability = {
      plugin: 'core',
      output_ports: [
        { id: 'record', label: 'Row data', schema: { type: 'json' } },
        { id: 'next', label: 'Next', schema: { type: 'execution' } },
      ],
      parameters: [
        { name: 'pref_label', output_context_kind: 'label', schema: { type: 'string' }, default: 'value' },
        { name: 'definition', output_context_kind: 'definition', schema: { type: 'string' }, default: '' },
      ],
    } as never;
    const [record, next] = nodePorts(capability).outputs;
    expect(outputPortPresentation(capability, record, {
      pref_label: 'First row', definition: 'First row as JSON.',
    })).toMatchObject({ label: 'First row', description: 'First row as JSON.' });
    expect(outputPortPresentation(capability, next, { pref_label: 'First row' }).label).toBe('Next');
  });

  it('uses declared context metadata regardless of parameter name or plugin', () => {
    const capability = {
      plugin: 'example',
      output_ports: [{ id: 'signal', label: 'Signal' }],
      parameters: [
        { name: 'caption', output_context_kind: 'label', output_context_port: 'signal', schema: { type: 'string' } },
        { name: 'definition', schema: { type: 'string' } },
      ],
    } as never;
    const port = nodePorts(capability).outputs[0];
    expect(outputPortPresentation(capability, port, { caption: 'Intensity', definition: 'Unrelated' }))
      .toMatchObject({ label: 'Intensity' });
    expect(workflowOutputContext(capability, port, { caption: 'Intensity', definition: 'Unrelated' }))
      .toEqual({ label: 'Intensity' });
  });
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

  it('connects execution-flow pins only to other execution-flow pins', () => {
    const execution = {
      id: 'true', label: 'True', schema: { type: 'execution' },
      semanticContract: 'execution_flow', typeKey: 'execution:execution_flow',
    };
    const executeInput = {
      id: 'execution', label: 'Execute', schema: { type: 'execution' },
      semanticContract: 'execution_flow', typeKey: 'execution:execution_flow',
    };

    expect(portMatchesPort(execution, executeInput)).toBe(true);
    expect(portMatchesPort(execution, {
      id: 'condition', label: 'Condition', schema: { type: 'boolean' }, typeKey: 'boolean',
    })).toBe(false);
    expect(portMatchesPort({
      id: 'value', label: 'Value', schema: { type: 'boolean' }, typeKey: 'boolean',
    }, executeInput)).toBe(false);
    expect(visualPortTypeKey(execution)).toBe('execution');
    expect(connectionTypeClass('execution', 'true')).toContain('sf-execution-true');
    expect(connectionTypeClass('execution', 'false')).toContain('sf-execution-false');
    expect(connectionTypeClass('execution', 'next')).toBe('sf-port-type-execution');
    expect(connectionTypeClass('boolean', 'false')).toBe('sf-port-type-boolean');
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

  it('shows only saved generic-core output context alongside its catalogue description', () => {
    const capability = {
      plugin: 'core',
      canonical_id: 'streamfind.inputs.select_paths',
      output_ports: [{ id: 'paths', label: 'Selected paths', description: 'Catalogue description.' }],
      parameters: [
        { name: 'pref_label', output_context_kind: 'label', schema: { type: 'string' }, default: 'value' },
        { name: 'definition', output_context_kind: 'definition', schema: { type: 'string' }, default: '' },
      ],
    } as never;
    const port = nodePorts(capability).outputs[0];

    expect(workflowOutputContext(capability, port, {
      pref_label: ' value ',
      definition: 'Paths chosen for this workflow.',
    })).toEqual({ label: 'value', definition: 'Paths chosen for this workflow.' });
    expect(workflowOutputContext(capability, port, {})).toEqual({});
    expect(port.label).toBe('Selected paths');
    expect(port.description).toBe('Catalogue description.');
    expect(outputPortPresentation(capability, port, {}).label).toBe('value');
  });

  it('passes connected output context to opted-in inputs without changing their type', () => {
    const target = {
      plugin: 'core',
      canonical_id: 'streamfind.outputs.write_table_csv',
      operation_role: 'variable',
      execution_effect: 'workflow_state_write',
      inherit_input_context: true,
    } as never;
    const input = {
      id: 'table',
      label: 'Table',
      description: 'A table to write.',
      schema: { type: 'table' },
      semanticContract: 'table',
      typeKey: 'table',
    };
    const source = {
      id: 'output:table',
      label: 'Current input table',
      description: 'Table read for this loop iteration.',
      schema: { type: 'table' },
      typeKey: 'table',
    };

    expect(connectedInputPortPresentation(target, input, source)).toMatchObject({
      id: 'table',
      label: 'Current input table',
      description: 'Table read for this loop iteration.',
      schema: { type: 'table' },
      semanticContract: 'table',
    });
    expect(connectedInputPortPresentation({
      plugin: 'mass_spec', canonical_id: 'native.plugin.mass_spec.write',
    } as never, input, source)).toEqual(input);
    expect(connectedInputPortPresentation({
      plugin: 'mass_spec', inherit_input_context: true,
    } as never, input, source).label).toBe('Current input table');
  });

  it('resolves multi-output context by output port and leaves plugin outputs fixed', () => {
    const generic = {
      plugin: 'core',
      canonical_id: 'streamfind.converters.table_columns_to_paired_arrays',
      output_ports: [
        { id: 'x_values', label: 'X values' },
        { id: 'y_values', label: 'Y values' },
      ],
      parameters: [
        { name: 'x_values_pref_label', output_context_kind: 'label', output_context_port: 'x_values', schema: { type: 'string' } },
        { name: 'x_values_definition', output_context_kind: 'definition', output_context_port: 'x_values', schema: { type: 'string' } },
        { name: 'y_values_pref_label', output_context_kind: 'label', output_context_port: 'y_values', schema: { type: 'string' } },
        { name: 'y_values_definition', output_context_kind: 'definition', output_context_port: 'y_values', schema: { type: 'string' } },
      ],
    } as never;
    const [xValues, yValues] = nodePorts(generic).outputs;
    expect(workflowOutputContext(generic, xValues, {
      x_values_pref_label: 'Retention time',
      x_values_definition: 'Retention time values in seconds.',
      y_values_pref_label: 'Intensity',
      y_values_definition: 'Signal intensity values.',
    })).toEqual({ label: 'Retention time', definition: 'Retention time values in seconds.' });
    expect(workflowOutputContext(generic, yValues, {
      x_values_pref_label: 'Retention time',
      y_values_pref_label: 'Intensity',
    })).toEqual({ label: 'Intensity' });

    const pluginCapability = {
      plugin: 'mass_spec',
      canonical_id: 'native.plugin.mass_spec.features',
      output_ports: [{ id: 'features', label: 'Features', description: 'Fixed feature result.' }],
      parameters: [
        { name: 'pref_label', schema: { type: 'string' }, default: 'value' },
        { name: 'definition', schema: { type: 'string' } },
      ],
    } as never;
    const featurePort = nodePorts(pluginCapability).outputs[0];
    expect(workflowOutputContext(pluginCapability, featurePort, {
      pref_label: 'Changed label', definition: 'Changed definition.',
    })).toEqual({});
    expect(outputPortPresentation(pluginCapability, featurePort, {
      pref_label: 'Changed label', definition: 'Changed definition.',
    })).toMatchObject({ label: 'Features', description: 'Fixed feature result.' });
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

  it('requires matching concrete types and a generic-value target for dynamic JSON values', () => {
    const booleanOutput = {
      id: 'condition',
      label: 'Condition',
      schema: { type: 'boolean' },
      typeKey: 'boolean',
    };
    const genericValueParameter = {
      name: 'left',
      schema: { type: 'json', 'x-streamfind-json-value': true },
    };
    const genericValueOutput = {
      id: 'selected',
      label: 'Selected value',
      schema: { type: 'json', 'x-streamfind-json-value': true },
      typeKey: 'structured_value',
    };

    expect(portMatchesParameter(booleanOutput, genericValueParameter as never)).toBe(false);
    expect(portMatchesParameter(genericValueOutput, {
      name: 'condition', schema: { type: 'json', 'x-streamfind-json-value': true },
    } as never)).toBe(true);
    expect(portMatchesParameter(genericValueOutput, {
      name: 'delimiter', schema: { type: 'string' },
    } as never)).toBe(false);
    expect(portMatchesParameter(genericValueOutput, {
      name: 'condition', schema: { type: 'boolean' },
    } as never)).toBe(false);
    expect(portMatchesParameter(genericValueOutput, {
      name: 'table', schema: { type: 'table' },
    } as never)).toBe(false);
    expect(portMatchesPort(genericValueOutput, {
      id: 'delimiter', label: 'CSV delimiter', schema: { type: 'string' }, typeKey: 'string',
    })).toBe(false);
    expect(portMatchesPort({
      id: 'text', label: 'Text', schema: { type: 'string' }, typeKey: 'string',
    }, {
      id: 'delimiter', label: 'CSV delimiter', schema: { type: 'string' }, typeKey: 'string',
    })).toBe(true);
  });

  it('requires an explicit conversion between integer and real base types', () => {
    const integerOutput = {
      id: 'integer', label: 'Integer', schema: { type: 'integer' }, typeKey: 'integer',
    };
    const realInput = {
      id: 'real', label: 'Real', schema: { type: 'real' }, typeKey: 'real',
    };
    expect(portMatchesPort(integerOutput, realInput)).toBe(false);
    const jsonInput = { id: 'value', label: 'JSON', schema: { type: 'json',
      'x-streamfind-json-value': true, 'x-streamfind-allow-structured-value': true }, typeKey: 'json' };
    expect(portMatchesPort(integerOutput, jsonInput)).toBe(false);
    expect(portMatchesPort(jsonInput, realInput)).toBe(false);
    expect(portMatchesPort(integerOutput, { ...jsonInput, schema: { ...jsonInput.schema,
      'x-streamfind-accept-scalar-conversion': true } })).toBe(true);
    expect(portMatchesPort(jsonInput, realInput)).toBe(false);
    expect(portMatchesPort(
      { ...realInput, schema: { type: 'number' } },
      realInput,
    )).toBe(true);
    expect(portMatchesParameter(integerOutput, {
      name: 'threshold', schema: { type: 'number' },
    } as never)).toBe(false);
    expect(portMatchesParameter(
      { id: 'path', label: 'Path', schema: { type: 'path' }, typeKey: 'path' },
      { name: 'path', schema: { type: 'string' } } as never,
    )).toBe(true);
  });

  it('checks every possible source type and the declared array item type', () => {
    expect(portMatchesPort(
      {
        id: 'value', label: 'Value', schema: { type: ['integer', 'string'] }, typeKey: 'union',
      },
      { id: 'text', label: 'Text', schema: { type: 'string' }, typeKey: 'string' },
    )).toBe(false);
    expect(portMatchesPort(
      {
        id: 'values', label: 'Values', schema: { type: 'array' }, typeKey: 'array',
      },
      {
        id: 'real_values', label: 'Real values', schema: { type: 'array', items: { type: 'real' } },
        typeKey: 'array<real>',
      },
    )).toBe(false);
    expect(portMatchesPort(
      {
        id: 'integer_values', label: 'Integer values',
        schema: { type: 'array', items: { type: 'integer' } }, typeKey: 'array<integer>',
      },
      {
        id: 'real_values', label: 'Real values', schema: { type: 'array', items: { type: 'real' } },
        typeKey: 'array<real>',
      },
    )).toBe(false);
  });

  it('allows structured JSON only when the generic target declares that support', () => {
    const record = { id: 'record', label: 'Record', schema: { type: 'json' }, typeKey: 'json' };
    expect(portMatchesPort(record, {
      id: 'value', label: 'Value', schema: { type: 'json', 'x-streamfind-json-value': true },
      typeKey: 'structured_value',
    })).toBe(false);
    expect(portMatchesPort(record, {
      id: 'value', label: 'Value', schema: {
        type: 'json', 'x-streamfind-json-value': true, 'x-streamfind-allow-structured-value': true,
      }, typeKey: 'structured_value',
    })).toBe(true);
  });

  it('accepts JSON at a JSON converter without accepting typed scalar outputs', () => {
    const target = {
      id: 'value', label: 'Value', semanticContract: 'json', schema: { type: 'json' }, typeKey: 'json',
    };
    expect(portMatchesPort({
      id: 'record', label: 'Record', semanticContract: 'record', schema: { type: 'json' }, typeKey: 'json',
    }, target)).toBe(true);
    expect(portMatchesPort({
      id: 'count', label: 'Count', schema: { type: 'integer' }, typeKey: 'integer',
    }, target)).toBe(false);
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

  it('matches typed array inputs by element type', () => {
    const source = {
      id: 'paths', label: 'Paths', semanticContract: 'selected_paths',
      schema: { type: 'array', items: { type: 'string' } }, typeKey: 'array',
    };
    const target = {
      id: 'arrays', label: 'Arrays', semanticContract: 'string_array',
      schema: { type: 'array', items: { type: 'string' } }, typeKey: 'array',
    };
    expect(portMatchesPort(source, target)).toBe(true);
    expect(portMatchesPort(source, { ...target, semanticContract: 'real_array',
      schema: { type: 'array', items: { type: 'real' } } })).toBe(false);
  });

  it('allows any array to connect to a many-valued array input', () => {
    const ports = nodePorts({ input_ports: [{
      id: 'values', label: 'Values', direction: 'input', cardinality: 'many',
      schema: { type: 'boolean' },
    }] } as never);
    expect(ports.inputs[0].multiple).toBe(true);
    expect(portMatchesPort(
      {
        id: 'paths', label: 'Paths', schema: { type: 'array', items: { type: 'string' } },
        typeKey: 'structured_value',
      },
      {
        id: 'columns', label: 'Column arrays', schema: {
          type: 'array', 'x-streamfind-allow-any-array': true,
        },
        typeKey: 'structured_value:column_arrays',
      },
    )).toBe(true);
    expect(portMatchesPort(
      { id: 'table', label: 'Table', schema: { type: 'table' }, typeKey: 'table' },
      {
        id: 'columns', label: 'Column arrays', schema: { type: 'array', 'x-streamfind-allow-any-array': true },
        typeKey: 'structured_value:column_arrays',
      },
    )).toBe(false);
    expect(portMatchesPort(
      { id: 'scalar', label: 'Scalar', schema: { type: 'string' }, typeKey: 'string' },
      {
        id: 'columns', label: 'Column arrays', schema: { type: 'array', 'x-streamfind-allow-any-array': true },
        typeKey: 'structured_value:column_arrays',
      },
    )).toBe(false);
    expect(portMatchesPort(
      {
        id: 'paths', label: 'Paths', schema: { type: 'array', items: { type: 'string' } },
        typeKey: 'structured_value',
      },
      {
        id: 'scalar', label: 'Scalar value', schema: { type: 'json', 'x-streamfind-json-value': true },
        typeKey: 'structured_value',
      },
    )).toBe(false);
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
