import { useEffect, useRef } from 'react';
import { VisualizationRenderer, type VisualizationRendererViewProps } from './VisualizationRenderer';

type Props = Omit<VisualizationRendererViewProps, 'spec' | 'className'> & {
  spec: VisualizationRendererViewProps['spec'] | null;
  className: string;
};

// Keep the renderer mounted across result reloads so its zoom and selection survive.
export function RetainedVisualization({ spec, className, ...props }: Props) {
  const previous = useRef<VisualizationRendererViewProps['spec'] | null>(null);
  useEffect(() => {
    if (spec) previous.current = spec;
  }, [spec]);
  const displayed = spec ?? previous.current;
  if (!displayed) return null;
  return (
    <div className={className} style={spec ? undefined : { visibility: 'hidden', position: 'absolute', pointerEvents: 'none' }} aria-hidden={!spec}>
      <VisualizationRenderer spec={displayed} {...props} />
    </div>
  );
}
