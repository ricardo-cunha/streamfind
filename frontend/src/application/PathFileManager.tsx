import { useEffect, useMemo, useRef, useState, type MouseEvent } from 'react';
import { type FileSystemEntry, streamfindApiClient } from '../framework/backend/streamfindApiClient';

type PathFileManagerProps = {
  client: streamfindApiClient;
  selectedPaths: string[];
  onAddPaths: (paths: string[]) => void;
  mode?: 'paths' | 'folder' | 'project-folder';
  initialPath?: string;
  onProjectSelectionChange?: (path: string) => void;
};

function pathSegments(path: string): Array<{ label: string; path: string }> {
  const normalized = path.replaceAll('/', '\\').replace(/[\\]+$/, '');
  if (!normalized && path.startsWith('/')) return [{ label: 'File system', path: '/' }];
  if (!normalized) return [];
  const drive = /^[A-Za-z]:/.exec(normalized)?.[0];
  if (!drive) return [{ label: normalized, path: normalized }];
  const result = [{ label: drive, path: `${drive}\\` }];
  let current = `${drive}\\`;
  normalized
    .slice(drive.length)
    .split('\\')
    .filter(Boolean)
    .forEach((segment) => {
      current = `${current.replace(/[\\]+$/, '')}\\${segment}`;
      result.push({ label: segment, path: current });
    });
  return result;
}

function fileIcon(entry: FileSystemEntry): string {
  return entry.isDirectory ? 'fa-solid fa-folder sf-file-icon-folder' : 'fa-solid fa-file sf-file-icon-file';
}

export function PathFileManager({
  client,
  selectedPaths,
  onAddPaths,
  mode = 'paths',
  initialPath = '',
  onProjectSelectionChange,
}: PathFileManagerProps) {
  const [currentPath, setCurrentPath] = useState('');
  const [entries, setEntries] = useState<FileSystemEntry[]>([]);
  const [shortcuts, setShortcuts] = useState<FileSystemEntry[]>([]);
  const [editingPath, setEditingPath] = useState<string | null>(null);
  const [search, setSearch] = useState('');
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);
  const [pendingPaths, setPendingPaths] = useState<string[]>(selectedPaths);
  const initialSelection = selectedPaths[0] ?? '';
  const selectionAnchor = useRef<string | null>(null);
  const requestId = useRef(0);

  const loadPath = (path: string) => {
    const id = ++requestId.current;
    setLoading(true);
    setError(null);
    if (mode !== 'paths') {
      setPendingPaths([]);
      onProjectSelectionChange?.('');
    }
    void client
      .browseFileSystem(path)
      .then((result) => {
        if (id !== requestId.current) return;
        setCurrentPath(result.path);
        setEntries(result.entries);
        if (result.shortcuts) setShortcuts(result.shortcuts);
        setEditingPath(null);
        setSearch('');
      })
      .catch((reason) => {
        if (id === requestId.current) setError(reason instanceof Error ? reason.message : 'Filesystem browse failed.');
      })
      .finally(() => {
        if (id === requestId.current) setLoading(false);
      });
  };

  useEffect(() => {
    const timer = window.setTimeout(() => {
      const id = ++requestId.current;
      const rootRequest = client.browseFileSystem('');
      const currentRequest = initialPath ? client.browseFileSystem(initialPath) : rootRequest;
      void Promise.all([rootRequest, currentRequest])
        .then(([root, current]) => {
          if (id !== requestId.current) return;
          setShortcuts(root.shortcuts ?? []);
          setCurrentPath(current.path);
          setEntries(current.entries);
          if (mode !== 'paths') {
            const selectedFolder = current.entries.find(
              (entry) => entry.path === initialSelection && entry.isDirectory &&
                (mode !== 'project-folder' || entry.name.toLowerCase().endsWith('.sf')),
            );
            setPendingPaths(selectedFolder ? [selectedFolder.path] : []);
            onProjectSelectionChange?.(selectedFolder?.path ?? '');
          }
        })
        .catch((reason) => setError(reason instanceof Error ? reason.message : 'Filesystem browse failed.'))
        .finally(() => setLoading(false));
    }, 0);
    return () => window.clearTimeout(timer);
  }, [client, initialPath, initialSelection, mode, onProjectSelectionChange]);

  const visibleEntries = useMemo(() => {
    const query = mode === 'paths' ? search.trim().toLocaleLowerCase() : '';
    return entries
      .filter((entry) => mode === 'paths' || entry.isDirectory)
      .filter((entry) => !query || entry.name.toLocaleLowerCase().includes(query))
      .sort((left, right) => {
        if (left.isDirectory !== right.isDirectory) return left.isDirectory ? -1 : 1;
        return left.name.localeCompare(right.name, undefined, { numeric: true, sensitivity: 'base' });
      });
  }, [entries, mode, search]);
  const breadcrumbs = pathSegments(currentPath);

  const selectEntry = (entry: FileSystemEntry, event: MouseEvent, contextSelection = false) => {
    event.preventDefault();
    const entryIndex = visibleEntries.findIndex((candidate) => candidate.path === entry.path);
    const anchorIndex = selectionAnchor.current
      ? visibleEntries.findIndex((candidate) => candidate.path === selectionAnchor.current)
      : -1;
    if (event.shiftKey && anchorIndex >= 0 && entryIndex >= 0) {
      const start = Math.min(anchorIndex, entryIndex);
      const end = Math.max(anchorIndex, entryIndex);
      const range = visibleEntries.slice(start, end + 1).map((candidate) => candidate.path);
      setPendingPaths((current) => [...current, ...range.filter((path) => !current.includes(path))]);
    } else if (event.ctrlKey || event.metaKey || contextSelection) {
      setPendingPaths((current) =>
        current.includes(entry.path) ? current.filter((path) => path !== entry.path) : [...current, entry.path],
      );
    } else {
      setPendingPaths([entry.path]);
    }
    selectionAnchor.current = entry.path;
  };

  return (
    <div className={`sf-windows-file-picker${mode !== 'paths' ? ' sf-folder-selection-file-picker' : ''}`}>
      <div className="sf-windows-toolbar">
        <button
          type="button"
          aria-label="Refresh current folder"
          title="Reload folders and files in the current folder"
          disabled={loading}
          onClick={() => loadPath(currentPath)}
        >
          <i className="fa-solid fa-rotate-right" />
        </button>
        {editingPath !== null ? (
          <input
            className="sf-windows-address-edit"
            aria-label="Folder path"
            autoFocus
            value={editingPath}
            onChange={(event) => setEditingPath(event.target.value)}
            onKeyDown={(event) => {
              if (event.key === 'Enter') {
                event.preventDefault();
                loadPath(editingPath.trim());
              } else if (event.key === 'Escape') {
                setEditingPath(null);
              }
            }}
            onBlur={() => setEditingPath(null)}
          />
        ) : (
          <div
            className="sf-windows-address-bar"
            aria-label="Current folder. Double-click to enter a path."
            title="Double-click to edit this path"
            onDoubleClick={() => setEditingPath(currentPath)}
          >
            {breadcrumbs.length ? breadcrumbs.map((segment) => (
              <span className="sf-windows-breadcrumb" key={segment.path}>
                <i className="fa-solid fa-chevron-right" />
                <button type="button" onClick={() => loadPath(segment.path)}>
                  {segment.label}
                </button>
              </span>
            )) : <span className="sf-windows-address-placeholder">This PC</span>}
          </div>
        )}
        {mode === 'paths' ? (
          <label className="sf-windows-search">
            <i className="fa-solid fa-magnifying-glass" />
            <input value={search} onChange={(event) => setSearch(event.target.value)} placeholder="Search" />
          </label>
        ) : null}
      </div>
      <div className="sf-windows-content">
        <aside className="sf-windows-sidebar" aria-label="Quick access folders">
          {shortcuts.length ? (
            <div className="sf-windows-sidebar-section sf-windows-quick-access">
              <strong>Quick access</strong>
              {shortcuts.map((shortcut) => (
                <button
                  type="button"
                  className={currentPath === shortcut.path ? 'selected' : ''}
                  key={shortcut.path}
                  onClick={() => loadPath(shortcut.path)}
                >
                  <i className={`fa-solid ${
                    shortcut.name === 'Home' ? 'fa-house' :
                      shortcut.name === 'This PC' || shortcut.name === 'File system' ? 'fa-computer' : 'fa-folder'
                  }`} />
                  {shortcut.name}
                </button>
              ))}
            </div>
          ) : null}
        </aside>
        <main className="sf-windows-file-list" aria-label="Files and folders">
          <div className="sf-windows-file-list-header">
            <span>Name</span>
            <span>Date modified</span>
            <span>Type</span>
            <span>Size</span>
          </div>
          {error ? <div className="sf-windows-empty sf-json-editor-error">{error}</div> : null}
          {loading ? <div className="sf-windows-empty">Loading…</div> : null}
          {!loading && !error && !visibleEntries.length ? (
            <div className="sf-windows-empty">
              {mode === 'project-folder' ? 'No .sf project folders in this location.' : 'No folders in this location.'}
            </div>
          ) : null}
          {visibleEntries.map((entry) => (
            <button
              type="button"
              className={`sf-windows-file-row${pendingPaths.includes(entry.path) ? ' selected' : ''}`}
              key={entry.path}
              onClick={(event) => {
                if (mode !== 'paths') {
                  event.preventDefault();
                  if (mode === 'project-folder' && !entry.name.toLocaleLowerCase().endsWith('.sf')) {
                    setPendingPaths([]);
                    onProjectSelectionChange?.('');
                    selectionAnchor.current = null;
                    return;
                  }
                  setPendingPaths([entry.path]);
                  onProjectSelectionChange?.(entry.path);
                  selectionAnchor.current = entry.path;
                } else {
                  selectEntry(entry, event);
                }
              }}
              onContextMenu={mode !== 'paths' ? (event) => event.preventDefault() : (event) => selectEntry(entry, event, true)}
              onDoubleClick={() => {
                if (
                  entry.isDirectory &&
                  (mode !== 'project-folder' || !entry.name.toLocaleLowerCase().endsWith('.sf'))
                ) loadPath(entry.path);
              }}
            >
              <span>
                <i className={fileIcon(entry)} /> {entry.name.replace(/[\\/]$/, '')}
              </span>
              <span>—</span>
              <span>{entry.isDirectory ? 'File folder' : 'File'}</span>
              <span>{entry.size ? `${Math.ceil(entry.size / 1024)} KB` : '—'}</span>
            </button>
          ))}
        </main>
      </div>
      {mode === 'paths' ? (
        <div className="sf-windows-file-name-bar">
          <span className="sf-windows-selection-count" aria-live="polite">
            {pendingPaths.length} path{pendingPaths.length === 1 ? '' : 's'} selected
          </span>
          <span className="sf-windows-selection-help">Shift-click or right-click to add a batch.</span>
          <button
            type="button"
            className="sf-button primary"
            disabled={!pendingPaths.length}
            onClick={() => {
              onAddPaths(pendingPaths);
              setPendingPaths([]);
              selectionAnchor.current = null;
            }}
          >
            <i className="fa-solid fa-plus" /> Add selected paths
          </button>
        </div>
      ) : null}
    </div>
  );
}
