import { useState } from 'react';
import type { streamfindApiClient } from '../framework/backend/streamfindApiClient';
import type { CapabilityParameter, JsonSchema } from '../framework/backend/protocol';
import { WorkspaceWindow } from '../framework/windows/WorkspaceWindows';
import { PathFileManager } from './PathFileManager';
import {
  fileParameterExtensions, isPathListParameter, normalizeInlineTableRows, parseCsvRows,
  schemaPropertyOrder, schemaTypeLabel, validateInlineTableRows, validateJsonValue,
} from './workflow/parameterModel';

type Props = {
  id: string;
  nodeNumber?: string;
  nodeTitle: string;
  parameter: CapabilityParameter;
  initialValue: unknown;
  client?: streamfindApiClient;
  scopeAvailable?: boolean;
  onSave: (value: unknown) => void;
  onClose: () => void;
};

export function ParameterWorkspaceWindow({ id, nodeNumber, nodeTitle, parameter, initialValue, client, scopeAvailable = true, onSave, onClose }: Props) {
  const [mode, setMode] = useState<'json' | 'table' | 'paths'>('json');
  const [text, setText] = useState(() => JSON.stringify(initialValue ?? (
    parameter.schema.type === 'array' || parameter.schema.type === 'table' ? [] : {}
  ), null, 2));
  const [rows, setRows] = useState<Record<string, unknown>[]>([]);
  const [error, setError] = useState<string | null>(null);
  const [preview, setPreview] = useState<{ rows: Record<string, unknown>[]; error?: string } | null>(null);
  const [paths, setPaths] = useState<string[]>([]);
  const columns = schemaPropertyOrder(parameter.schema);
  const parseRows = () => {
    const parsed: unknown = JSON.parse(text);
    if (!Array.isArray(parsed) || parsed.some((row) => !row || typeof row !== 'object' || Array.isArray(row)))
      throw new Error('Table JSON must be an array of row objects.');
    return parsed as Record<string, unknown>[];
  };
  const save = () => {
    try {
      const parsed: unknown = JSON.parse(text);
      const value = parameter.schema.type === 'table' && Array.isArray(parsed)
        ? normalizeInlineTableRows(parameter, parsed as Record<string, unknown>[]) : parsed;
      const issue = validateJsonValue(value, parameter.schema);
      if (issue) { setError(issue); return; }
      onSave(value);
    } catch (issue) { setError(issue instanceof Error ? issue.message : 'Invalid JSON.'); }
  };
  const openTable = () => {
    try { setRows(parseRows()); setError(null); setPreview(null); setMode('table'); }
    catch (issue) { setError(issue instanceof Error ? issue.message : 'Invalid table JSON.'); }
  };
  const saveTable = () => {
    const issue = validateInlineTableRows(parameter, rows);
    if (issue) { setError(issue); return; }
    setText(JSON.stringify(normalizeInlineTableRows(parameter, rows), null, 2));
    setError(null); setMode('json');
  };
  const importCsv = async (file: File) => {
    try {
      const parsed = parseCsvRows(await file.text(), columns);
      if (mode === 'table') {
        setPreview({ rows: parsed.rows ?? [], error: parsed.error || (parsed.rows && validateInlineTableRows(parameter, parsed.rows)) || undefined });
      } else {
        if (parsed.error || !parsed.rows) { setError(parsed.error || 'CSV could not be parsed.'); return; }
        setText(JSON.stringify(parsed.rows, null, 2)); setError(null);
      }
    } catch (issue) { setError(issue instanceof Error ? issue.message : 'CSV could not be read.'); }
  };
  const choosePaths = async (column: string, schema: JsonSchema, folders: boolean) => {
    if (!client) return;
    try {
      const extensions = Array.isArray(schema.extensions) ? schema.extensions.filter((x): x is string => typeof x === 'string') : [];
      const selected = folders ? await client.pickFolders() : await client.pickFiles(extensions);
      setRows((current) => [...current, ...selected.map((path) =>
        Object.fromEntries(columns.map((name) => [name, name === column ? path : ''])))]);
    } catch (issue) { setError(issue instanceof Error ? issue.message : 'Path selection failed.'); }
  };
  const openPaths = () => {
    try {
      const parsed: unknown = JSON.parse(text);
      setPaths(Array.isArray(parsed) ? parsed.filter((x): x is string => typeof x === 'string') : []);
      setError(null); setMode('paths');
    } catch { setError('Fix the JSON before selecting paths.'); }
  };
  const csvButton = (
    <label className="sf-button secondary"><i className="fa-solid fa-file-csv" /> {mode === 'table' ? 'Import CSV' : 'Load CSV'}
      <input hidden type="file" accept=".csv,text/csv" onChange={(event) => {
        const file = event.target.files?.[0]; if (file) void importCsv(file); event.currentTarget.value = '';
      }} />
    </label>
  );
  return (
    <WorkspaceWindow id={id} title={parameter.label || parameter.name} nodeNumber={nodeNumber}
      kind={`${nodeTitle} · ${mode === 'table' ? 'Table editor' : mode === 'paths' ? 'Path selector' : 'JSON editor'}`}
      subtitle={`Type: ${schemaTypeLabel(parameter.schema)}`} backdropClassName="sf-json-editor-overlay"
      className={`sf-json-editor-modal${mode === 'table' ? ' sf-table-editor-modal' : mode === 'paths' ? ' sf-path-wizard-modal' : ''}`}
      closeLabel="Close parameter editor" onClose={onClose} dismissOnBackdrop={false}>
      {mode === 'json' && <textarea value={text} spellCheck={false} aria-label="JSON value"
        onChange={(event) => { setText(event.target.value); setError(null); }} />}
      {mode === 'table' && <>
        <div className="sf-table-editor-content"><table><thead><tr>
          {columns.map((column) => {
            const schema = parameter.schema.properties?.[column]?.items || parameter.schema.properties?.[column] || {};
            return <th key={column}><span>{column}{parameter.schema.required?.includes(column) ? ' *' : ''}</span>
              <small>{schema.type || 'value'}</small>
              {schema.type === 'path' && <div className="sf-table-editor-path-actions">
                <button type="button" className="sf-button secondary" onClick={() => void choosePaths(column, schema, false)}>Choose files</button>
                <button type="button" className="sf-button secondary" onClick={() => void choosePaths(column, schema, true)}>Choose folders</button>
              </div>}
            </th>;
          })}<th aria-label="Row actions" />
        </tr></thead><tbody>
          {rows.map((row, index) => <tr key={index}>
            {columns.map((column) => {
              const schema = parameter.schema.properties?.[column]?.items || parameter.schema.properties?.[column] || {};
              const listId = `${id}-${index}-${column}`;
              return <td key={column}><input aria-label={`${schema.title || column} row ${index + 1}`}
                list={schema.enum?.length ? listId : undefined} value={String(row[column] ?? '')}
                onChange={(event) => { const value = event.target.value; setRows((current) =>
                  current.map((item, i) => i === index ? { ...item, [column]: value } : item)); setError(null); }} />
                {!!schema.enum?.length && <datalist id={listId}>{schema.enum.map((value) =>
                  <option key={String(value)} value={String(value)} />)}</datalist>}
              </td>;
            })}
            <td><button type="button" className="sf-button secondary" onClick={() => setRows((current) =>
              current.filter((_, i) => i !== index))}>Remove</button></td>
          </tr>)}
        </tbody></table>{!rows.length && <p className="sf-table-editor-empty">No rows added.</p>}</div>
        {preview && <div className="sf-table-csv-preview"><strong>CSV preview</strong>
          <span>{preview.error || `${preview.rows.length} rows ready to import.`}</span>
          {!preview.error && <button type="button" className="sf-button secondary" onClick={() => {
            setRows((current) => [...current, ...preview.rows]); setPreview(null);
          }}>Accept preview</button>}
          <button type="button" className="sf-button secondary" onClick={() => setPreview(null)}>Dismiss</button>
        </div>}
      </>}
      {mode === 'paths' && client && <PathFileManager client={client} selectedPaths={paths}
        onAddPaths={(added) => setPaths((current) => [...new Set([...current, ...added])])} />}
      {!scopeAvailable && <div className="sf-json-editor-error" role="status">Return to this workflow canvas to save the draft.</div>}
      {error && <div className="sf-json-editor-error" role="alert">{error}</div>}
      <footer>
        {mode === 'json' && <>
          <button type="button" className="sf-button secondary" onClick={onClose}>Cancel</button>
          {isPathListParameter(parameter) && <button type="button" className="sf-button secondary" onClick={openPaths}>Add files/folders</button>}
          {parameter.schema.type === 'table' && parameter.schema.properties && <>{csvButton}<button type="button" className="sf-button secondary" onClick={openTable}>Edit as table</button></>}
          <button type="button" className="sf-button" disabled={!scopeAvailable} onClick={save}>Save</button>
        </>}
        {mode === 'table' && <>{csvButton}
          <button type="button" className="sf-button secondary" onClick={() => setRows((current) =>
            [...current, Object.fromEntries(columns.map((column) => [column, '']))])}>Add row</button>
          <button type="button" className="sf-button secondary" onClick={() => { setMode('json'); setError(null); }}>Cancel</button>
          <button type="button" className="sf-button" onClick={saveTable}>Save table</button>
        </>}
        {mode === 'paths' && <>
          <button type="button" className="sf-button secondary" onClick={() => setMode('json')}>Cancel</button>
          <button type="button" className="sf-button" onClick={() => { setText(JSON.stringify(paths, null, 2)); setMode('json'); }}>Done</button>
        </>}
      </footer>
    </WorkspaceWindow>
  );
}
