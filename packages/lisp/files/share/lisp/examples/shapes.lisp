;;;; shapes.lisp: CLOS classes, generic functions and a condition
(define-condition bad-size (error) ((value :initarg :value :reader value))
  (:report (lambda (c s) (format s "bad size: ~a" (value c)))))

(defclass shape () ((name :initarg :name :reader name)))
(defclass circle (shape) ((r :initarg :r :reader r)))
(defclass rect (shape) ((w :initarg :w :reader w) (h :initarg :h :reader h)))

(defgeneric area (s))
(defmethod area ((c circle)) (* pi (r c) (r c)))
(defmethod area ((x rect)) (* (w x) (h x)))
(defmethod area :before ((s shape))
  (when (and (typep s 'rect) (minusp (w s))) (error 'bad-size :value (w s))))

(dolist (s (list (make-instance 'circle :name "circle" :r 1)
                 (make-instance 'rect :name "rect" :w 3 :h 4)
                 (make-instance 'rect :name "broken" :w -1 :h 2)))
  (handler-case (format t "~8a ~,3f~%" (name s) (area s))
    (bad-size (e) (format t "~8a ~a~%" (name s) e))))
