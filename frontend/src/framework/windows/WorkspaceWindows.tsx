import {
  createContext, useCallback, useContext, useEffect, useId, useLayoutEffect, useMemo, useRef, useState,
  type ReactNode,
} from 'react';
import { createPortal } from 'react-dom';

type WindowDetails = { title: string; kind: string; nodeNumber?: string };
type WindowRegistration = WindowDetails & { parentId?: string; close?: () => void };
type WindowEntry = WindowRegistration & { id: string; minimized: boolean; maximized: boolean };
type WindowContext = {
  entries: WindowEntry[];
  activeId: string | null;
  register: (id: string, details: WindowRegistration) => void;
  unregister: (id: string) => void;
  activate: (id: string) => void;
  returnTo: (id: string) => void;
  minimize: (id: string) => void;
  toggleMaximize: (id: string) => void;
};
const Context = createContext<WindowContext | null>(null);
const ParentWindowContext = createContext<{ id: string; closeAll: () => void } | undefined>(undefined);

export function useWorkspaceWindows() {
  return useContext(Context);
}

export function WorkspaceWindowsProvider({ children }: { children: ReactNode }) {
  const [entries, setEntries] = useState<WindowEntry[]>([]);
  const register = useCallback((id: string, details: WindowRegistration) => {
    setEntries((current) => {
      const existing = current.find((entry) => entry.id === id);
      if (existing) return current.map((entry) => entry.id === id ? { ...entry, ...details } : entry);
      return [...current.map((entry) => ({ ...entry, minimized: true })), { ...details, id, minimized: false, maximized: true }];
    });
  }, []);
  const unregister = useCallback((id: string) => setEntries((current) => current.filter((entry) => entry.id !== id)), []);
  const activate = useCallback((id: string) => {
    setEntries((current) => {
      let active = id;
      const visited = new Set([id]);
      for (;;) {
        const child = current.find((entry) => entry.parentId === active && !visited.has(entry.id));
        if (!child) break;
        active = child.id;
        visited.add(active);
      }
      return current.map((entry) => ({ ...entry, minimized: entry.id !== active }));
    });
  }, []);
  const minimize = useCallback((id: string) => {
    setEntries((current) => {
      if (!current.some((entry) => entry.id === id)) return current;
      return current.map((entry) => ({ ...entry, minimized: true }));
    });
  }, []);
  const returnTo = useCallback((id: string) => {
    setEntries((current) => current.map((entry) => ({ ...entry, minimized: entry.id !== id })));
  }, []);
  const toggleMaximize = useCallback((id: string) => {
    setEntries((current) => current.map((entry) => entry.id === id ? { ...entry, maximized: !entry.maximized } : entry));
  }, []);
  const activeId = entries.find((entry) => !entry.minimized)?.id ?? null;
  const value = useMemo(() => ({ entries, activeId, register, unregister, activate, returnTo, minimize, toggleMaximize }),
    [entries, activeId, register, unregister, activate, returnTo, minimize, toggleMaximize]);
  return (
    <Context.Provider value={value}>
      {children}
      {entries.some((entry) => entry.minimized) && createPortal(
        <aside className="sf-window-dock" aria-label="Minimized workspace windows">
          {entries.filter((entry) => entry.minimized && !entry.parentId).map((entry) => (
            <div className="sf-window-dock-entry" key={entry.id}>
              <button type="button" className="sf-window-dock-restore" onClick={() => activate(entry.id)} title={`Restore ${entry.title}`}>
                {entry.nodeNumber && <span className="sf-window-dock-node">{entry.nodeNumber}</span>}
                <span className="sf-window-dock-text"><strong>{entry.title}</strong><small>{entry.kind}</small></span>
              </button>
              <div className="sf-window-controls">
                <button type="button" className="sf-icon-button" aria-label={`Close ${entry.title}`}
                  title="Close" onClick={() => entry.close?.()}><i className="fa-solid fa-xmark" /></button>
              </div>
            </div>
          ))}
        </aside>, document.body)}
    </Context.Provider>
  );
}

type WorkspaceWindowProps = WindowDetails & {
  id?: string;
  subtitle?: string;
  backdropClassName: string;
  className: string;
  closeLabel: string;
  dismissOnBackdrop?: boolean;
  onClose: () => void;
  showHeader?: boolean;
  children: ReactNode;
};

// Keep the window and its children mounted while docked, including viewer state and editor drafts.
export function WorkspaceWindow(props: WorkspaceWindowProps) {
  const context = useWorkspaceWindows();
  if (!context) return <WorkspaceWindowsProvider><WorkspaceWindow {...props} /></WorkspaceWindowsProvider>;
  return <ConnectedWorkspaceWindow {...props} context={context} />;
}

function ConnectedWorkspaceWindow({
  id, title, kind, nodeNumber, subtitle, backdropClassName, className, closeLabel, onClose, dismissOnBackdrop = true,
  showHeader = true, children, context,
}: WorkspaceWindowProps & { context: WindowContext }) {
  const generatedId = useId();
  const windowId = id ?? generatedId;
  const parent = useContext(ParentWindowContext);
  const parentId = parent?.id;
  const { register, unregister, minimize, toggleMaximize, entries, activeId, returnTo } = context;
  const closeRef = useRef(onClose);
  closeRef.current = onClose;
  const closeWindow = useCallback(() => {
    if (parentId) returnTo(parentId);
    closeRef.current();
  }, [parentId, returnTo]);
  const closeAll = useCallback(() => {
    if (parent) parent.closeAll();
    else closeRef.current();
  }, [parent]);
  const childContext = useMemo(() => ({ id: windowId, closeAll }), [windowId, closeAll]);
  useLayoutEffect(() => {
    register(windowId, { title, kind, nodeNumber, parentId, close: parentId ? undefined : () => closeRef.current() });
    return () => unregister(windowId);
  }, [windowId, parentId, register, unregister]);
  useLayoutEffect(() => {
    register(windowId, { title, kind, nodeNumber, parentId });
  }, [windowId, title, kind, nodeNumber, parentId, register]);
  const entry = entries.find((item) => item.id === windowId);
  const minimized = entry?.minimized ?? false;
  const maximized = entry?.maximized ?? true;
  const windowRef = useRef<HTMLElement>(null);
  const restoredSize = useRef<{ width: string; height: string } | null>(null);
  const changeWindowSize = () => {
    const element = windowRef.current;
    if (!element) return;
    if (maximized) {
      // Start with a useful smaller size when there is no previous manual size.
      element.style.width = restoredSize.current?.width || '';
      element.style.height = restoredSize.current?.height || '';
    } else {
      const bounds = element.getBoundingClientRect();
      restoredSize.current = { width: `${bounds.width}px`, height: `${bounds.height}px` };
      element.style.removeProperty('width');
      element.style.removeProperty('height');
    }
    toggleMaximize(windowId);
  };
  useLayoutEffect(() => {
    const element = windowRef.current;
    if (!element || !maximized || minimized || typeof ResizeObserver === 'undefined') return;
    const observer = new ResizeObserver(() => {
      // Native CSS resizing writes inline dimensions. Treat that as leaving maximized mode.
      if (element.style.width || element.style.height) toggleMaximize(windowId);
    });
    observer.observe(element);
    return () => observer.disconnect();
  }, [maximized, minimized, toggleMaximize, windowId]);
  const wasMinimized = useRef(false);
  useLayoutEffect(() => {
    if (wasMinimized.current && !minimized) {
      // Size-aware viewers can redraw after their container becomes visible again.
      window.dispatchEvent(new Event('resize'));
    }
    wasMinimized.current = minimized;
  }, [minimized]);
  useEffect(() => {
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key !== 'Escape' || activeId !== windowId || document.querySelector('.sf-ontology-wiki-layer')) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      closeWindow();
    };
    window.addEventListener('keydown', handleKeyDown, true);
    return () => window.removeEventListener('keydown', handleKeyDown, true);
  }, [activeId, windowId, closeWindow]);
  const controls = (
    <div className={`sf-window-controls${showHeader ? '' : ' sf-window-controls-floating'}`}>
      {parentId && <button type="button" className="sf-icon-button" aria-label="Return to main viewer"
        title="Return to main viewer" onClick={closeWindow}><i className="fa-solid fa-arrow-left" /></button>}
      <button type="button" className="sf-icon-button" aria-label="Minimize window" title="Minimize"
        onClick={() => minimize(windowId)}><i className="fa-solid fa-window-minimize" /></button>
      <button type="button" className="sf-icon-button" aria-label={maximized ? 'Restore window size' : 'Maximize window'}
        title={maximized ? 'Restore size' : 'Maximize'} onClick={changeWindowSize}>
        <i className={`fa-solid ${maximized ? 'fa-window-restore' : 'fa-window-maximize'}`} />
      </button>
      <button type="button" className="sf-icon-button" aria-label={closeLabel} title="Close" onClick={closeAll}>
        <i className="fa-solid fa-xmark" />
      </button>
    </div>
  );
  return createPortal(
    <div className={`${backdropClassName} sf-workspace-window-backdrop`} role="presentation"
      hidden={minimized} onMouseDown={(event) => { event.stopPropagation(); if (dismissOnBackdrop) closeWindow(); }}>
      <section ref={windowRef} className={`${className} sf-workspace-window${maximized ? ' sf-window-maximized' : ''}`}
        role="dialog" aria-modal={!minimized} aria-label={title} onMouseDown={(event) => event.stopPropagation()}>
        {showHeader ? <header><div><h2>{title}</h2>{subtitle && <small>{subtitle}</small>}</div>{controls}</header> : controls}
        <ParentWindowContext.Provider value={childContext}>{children}</ParentWindowContext.Provider>
      </section>
    </div>, document.body,
  );
}
