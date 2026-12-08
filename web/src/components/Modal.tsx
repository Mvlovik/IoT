import type { ReactNode } from 'react';

interface ModalProps {
  title: string;
  children: ReactNode;
  onClose: () => void;
}

export default function Modal({ title, children, onClose }: ModalProps) {
  return (
    <div className="modal-backdrop" onMouseDown={onClose}>
      <div className="modal" onMouseDown={event => event.stopPropagation()}>
        <div className="modal-head">
          <h3>{title}</h3>
          <button className="button subtle" type="button" onClick={onClose}>Закрыть</button>
        </div>
        <div className="modal-body">{children}</div>
      </div>
    </div>
  );
}
