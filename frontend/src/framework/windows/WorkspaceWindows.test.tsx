import { useState } from 'react';
import { cleanup, fireEvent, render, screen } from '@testing-library/react';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { WorkspaceWindow, WorkspaceWindowsProvider } from './WorkspaceWindows';

afterEach(cleanup);

function Example({ id, onClose }: { id: string; onClose: () => void }) {
  const [value, setValue] = useState('');
  return <WorkspaceWindow id={id} title={id} kind="JSON editor" nodeNumber={id}
    backdropClassName="sf-json-editor-overlay" className="sf-json-editor-modal"
    closeLabel="Close editor" onClose={onClose}>
    <input aria-label={`Draft ${id}`} value={value} onChange={(event) => setValue(event.target.value)} />
  </WorkspaceWindow>;
}

describe('workspace windows', () => {
  it('closes a docked viewer without restoring it', () => {
    function Viewer() {
      const [open, setOpen] = useState(true);
      return open && <WorkspaceWindow id="viewer" title="Results" kind="Table viewer"
        backdropClassName="sf-artifact-viewer-backdrop" className="sf-artifact-viewer wide"
        closeLabel="Close results" onClose={() => setOpen(false)}>
        <button type="button" onClick={() => undefined}>Content</button>
      </WorkspaceWindow>;
    }
    render(<WorkspaceWindowsProvider><Viewer /></WorkspaceWindowsProvider>);
    fireEvent.click(screen.getByRole('button', { name: 'Minimize window' }));
    fireEvent.click(screen.getByRole('button', { name: 'Close Results' }));
    expect(screen.queryByRole('complementary', { name: 'Minimized workspace windows' })).not.toBeInTheDocument();
    expect(screen.queryByRole('dialog')).not.toBeInTheDocument();
  });

  it('closes the parent and its detail page from the dock', () => {
    function Viewer() {
      const [open, setOpen] = useState(true);
      return open && <WorkspaceWindow title="Results" kind="Table viewer"
        backdropClassName="sf-artifact-viewer-backdrop" className="sf-artifact-viewer wide"
        closeLabel="Close results" onClose={() => setOpen(false)}>
        <WorkspaceWindow title="Details" kind="Detail page"
          backdropClassName="sf-suspect-modal-backdrop" className="sf-suspect-modal"
          closeLabel="Close details" onClose={() => undefined}>Detail content</WorkspaceWindow>
      </WorkspaceWindow>;
    }
    render(<WorkspaceWindowsProvider><Viewer /></WorkspaceWindowsProvider>);
    fireEvent.click(screen.getByRole('button', { name: 'Minimize window' }));
    fireEvent.click(screen.getByRole('button', { name: 'Close Results' }));
    expect(screen.queryByText('Detail content')).not.toBeInTheDocument();
    expect(screen.queryByRole('complementary', { name: 'Minimized workspace windows' })).not.toBeInTheDocument();
  });

  it('returns from a nested viewer page with Back or Escape and restores the whole viewer from the dock', () => {
    function Viewer() {
      const [detail, setDetail] = useState(false);
      return <WorkspaceWindow id="viewer" title="Results" kind="Table viewer"
        backdropClassName="sf-artifact-viewer-backdrop" className="sf-artifact-viewer wide"
        closeLabel="Close results" onClose={() => undefined}>
        <button type="button" onClick={() => setDetail(true)}>Open details</button>
        {detail && <WorkspaceWindow title="Suspect" kind="Suspect details"
          backdropClassName="sf-suspect-modal-backdrop" className="sf-suspect-modal"
          closeLabel="Close details" onClose={() => setDetail(false)}>
          <input aria-label="Detail selection" defaultValue="selected" />
        </WorkspaceWindow>}
      </WorkspaceWindow>;
    }
    render(<WorkspaceWindowsProvider><Viewer /></WorkspaceWindowsProvider>);
    fireEvent.click(screen.getByRole('button', { name: 'Open details' }));
    fireEvent.change(screen.getByRole('textbox', { name: 'Detail selection' }), { target: { value: 'kept' } });
    fireEvent.click(screen.getByRole('button', { name: 'Minimize window' }));
    expect(screen.queryByRole('dialog')).not.toBeInTheDocument();
    fireEvent.click(screen.getByRole('button', { name: /Results.*Table viewer/ }));
    expect(screen.getByRole('textbox', { name: 'Detail selection' })).toHaveValue('kept');
    fireEvent.keyDown(window, { key: 'Escape' });
    expect(screen.getByRole('dialog', { name: 'Results' })).toBeVisible();
    fireEvent.click(screen.getByRole('button', { name: 'Open details' }));
    fireEvent.click(screen.getByRole('button', { name: 'Return to main viewer' }));
    expect(screen.getByRole('dialog', { name: 'Results' })).toBeVisible();
  });

  it('docks multiple windows and restores their drafts and size', () => {
    const close = vi.fn();
    render(<WorkspaceWindowsProvider><Example id="1" onClose={close} /><Example id="2" onClose={close} /></WorkspaceWindowsProvider>);
    expect(screen.getByRole('dialog')).toHaveClass('sf-window-maximized');
    fireEvent.click(screen.getByRole('button', { name: 'Restore window size' }));
    expect(screen.getByRole('dialog')).not.toHaveClass('sf-window-maximized');
    fireEvent.click(screen.getByRole('button', { name: 'Maximize window' }));
    fireEvent.change(screen.getByRole('textbox', { name: 'Draft 2' }), { target: { value: 'unsaved' } });
    fireEvent.click(screen.getByRole('button', { name: 'Minimize window' }));
    expect(screen.queryByRole('dialog')).not.toBeInTheDocument();
    fireEvent.click(screen.getByRole('button', { name: /1.*JSON editor/ }));
    fireEvent.change(screen.getByRole('textbox', { name: 'Draft 1' }), { target: { value: 'other' } });
    fireEvent.click(screen.getByRole('button', { name: 'Minimize window' }));
    fireEvent.click(screen.getByRole('button', { name: /2.*JSON editor/ }));
    expect(screen.getByRole('textbox', { name: 'Draft 2' })).toHaveValue('unsaved');
    expect(screen.getByRole('dialog')).toHaveClass('sf-window-maximized');
    fireEvent.keyDown(window, { key: 'Escape' });
    expect(close).toHaveBeenCalledOnce();
  });
});
