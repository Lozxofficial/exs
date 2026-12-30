;;;; prelude.lisp: the parts of exs Common Lisp written in Lisp.
;;;; Built into the lisp binary and evaluated at startup.

;;; ---- definitions ----

(defmacro defvar (name &optional (value nil value-p) doc)
  (declare (ignore doc))
  `(progn (%proclaim-special ',name)
          ,(if value-p `(unless (boundp ',name) (set ',name ,value)))
          ',name))

(defmacro defparameter (name value &optional doc)
  (declare (ignore doc))
  `(progn (%proclaim-special ',name) (set ',name ,value) ',name))

(defmacro defconstant (name value &optional doc)
  (declare (ignore doc))
  `(progn (%defconstant ',name ,value) ',name))

(defmacro declaim (&rest specs)
  `(progn ,@(mapcan (lambda (s)
                      (if (and (consp s) (eq (car s) 'special))
                          (list `(%proclaim-special ,@(mapcar (lambda (x) `',x) (cdr s))))))
                    specs)
          nil))

(defun proclaim (spec)
  (when (and (consp spec) (eq (car spec) 'special))
    (apply #'%proclaim-special (cdr spec)))
  nil)

;; One package: these are accepted so ordinary programs load.
(defmacro in-package (name) `(setq *package* ,(string name)))
(defmacro defpackage (name &rest options) (declare (ignore options)) `(string ',name))
(defun use-package (&rest args) (declare (ignore args)) t)
(defun export (&rest args) (declare (ignore args)) t)
(defun import (&rest args) (declare (ignore args)) t)
(defun shadow (&rest args) (declare (ignore args)) t)
(defun shadowing-import (&rest args) (declare (ignore args)) t)
(defun unexport (&rest args) (declare (ignore args)) t)
(defun find-package (name) (string name))
(defun package-name (p) (string p))
(defun make-package (name &rest args) (declare (ignore args)) (string name))
(defun unintern (sym &optional package) (declare (ignore sym package)) t)
(defmacro do-symbols ((var &optional package result) &body body)
  (declare (ignore var package body))
  result)
(defun provide (name) (pushnew (string name) *modules* :test #'string=) t)
(defun require (name &optional paths)
  (declare (ignore paths))
  (or (member (string name) *modules* :test #'string-equal)
      (let ((file (concatenate 'string (string-downcase (string name)) ".lisp")))
        (when (probe-file file) (load file) t))))

(defmacro lambda (&whole form &rest rest) (declare (ignore rest)) `(function ,form))

(defmacro deftype (name lambda-list &body body)
  `(progn (%deftype ',name (lambda (&optional args)
                             (destructuring-bind ,lambda-list args ,@body)))
          ',name))

(defun documentation (x type) (declare (ignore x type)) nil)
(defun (setf documentation) (value x type) (declare (ignore x type)) value)

;;; ---- control ----

(defmacro prog1 (first &body rest)
  (let ((g (gensym)))
    `(let ((,g ,first)) ,@rest ,g)))

(defmacro prog2 (first second &body rest)
  `(progn ,first (prog1 ,second ,@rest)))

(defmacro prog (vars &body body)
  `(block nil (let ,vars (tagbody ,@body))))

(defmacro prog* (vars &body body)
  `(block nil (let* ,vars (tagbody ,@body))))

(defun %case-test (keys)
  (cond ((member keys '(t otherwise)) t)
        ((listp keys) `(member %key ',keys))
        (t `(eql %key ',keys))))

(defmacro case (keyform &body clauses)
  (let ((g (gensym)))
    `(let ((,g ,keyform))
       (cond ,@(mapcar (lambda (c)
                         (let ((keys (car c)))
                           `(,(cond ((member keys '(t otherwise)) t)
                                    ((listp keys) `(member ,g ',keys))
                                    (t `(eql ,g ',keys)))
                             nil ,@(cdr c))))
                       clauses)))))

(defmacro ecase (keyform &body clauses)
  (let ((g (gensym)))
    `(let ((,g ,keyform))
       (case ,g ,@clauses
         (otherwise (error 'type-error :datum ,g
                                       :expected-type '(member ,@(mapcan (lambda (c) (if (listp (car c)) (copy-list (car c)) (list (car c)))) clauses))))))))

(defmacro ccase (keyform &body clauses) `(ecase ,keyform ,@clauses))

(defmacro typecase (keyform &body clauses)
  (let ((g (gensym)))
    `(let ((,g ,keyform))
       (cond ,@(mapcar (lambda (c)
                         `(,(if (member (car c) '(t otherwise)) t `(typep ,g ',(car c)))
                           nil ,@(cdr c)))
                       clauses)))))

(defmacro etypecase (keyform &body clauses)
  (let ((g (gensym)))
    `(let ((,g ,keyform))
       (typecase ,g ,@clauses
         (otherwise (error 'type-error :datum ,g :expected-type '(or ,@(mapcar #'car clauses))))))))

(defmacro ctypecase (keyform &body clauses) `(etypecase ,keyform ,@clauses))

(defmacro do (vars (end-test &rest result) &body body)
  (let ((top (gensym)) (end (gensym)))
    `(block nil
       (let ,(mapcar (lambda (v) (if (consp v) (list (car v) (cadr v)) v)) vars)
         (tagbody
           ,top
           (if ,end-test (go ,end))
           (tagbody ,@body)
           (psetq ,@(mapcan (lambda (v) (if (and (consp v) (cddr v)) (list (car v) (caddr v)))) vars))
           (go ,top)
           ,end)
         (return-from nil (progn ,@result))))))

(defmacro do* (vars (end-test &rest result) &body body)
  (let ((top (gensym)) (end (gensym)))
    `(block nil
       (let* ,(mapcar (lambda (v) (if (consp v) (list (car v) (cadr v)) v)) vars)
         (tagbody
           ,top
           (if ,end-test (go ,end))
           (tagbody ,@body)
           (setq ,@(mapcan (lambda (v) (if (and (consp v) (cddr v)) (list (car v) (caddr v)))) vars))
           (go ,top)
           ,end)
         (return-from nil (progn ,@result))))))

(defmacro dolist ((var list &optional result) &body body)
  (let ((l (gensym)) (top (gensym)))
    `(block nil
       (let ((,l ,list))
         (tagbody
           ,top
           (when (consp ,l)
             (let ((,var (car ,l)))
               (tagbody ,@body))
             (setq ,l (cdr ,l))
             (go ,top)))
         ,(if result `(let ((,var nil)) (declare (ignorable ,var)) ,result) nil)))))

(defmacro dotimes ((var count &optional result) &body body)
  (let ((n (gensym)) (top (gensym)))
    `(block nil
       (let ((,n ,count) (,var 0))
         (tagbody
           ,top
           (when (< ,var ,n)
             (tagbody ,@body)
             (setq ,var (1+ ,var))
             (go ,top)))
         ,result))))

(defmacro multiple-value-list (form) `(multiple-value-call #'list ,form))

(defmacro multiple-value-setq (vars form)
  (let ((temps (mapcar (lambda (v) (declare (ignore v)) (gensym)) vars)))
    `(multiple-value-bind ,temps ,form
       ,@(mapcar (lambda (v g) `(setf ,v ,g)) vars temps)
       ,(car temps))))

(defmacro nth-value (n form) `(nth ,n (multiple-value-list ,form)))

(defun complement (f) (lambda (&rest args) (not (apply f args))))
(defun constantly (value) (lambda (&rest args) (declare (ignore args)) value))

;;; ---- places ----

;; Splits a place into bindings for its subforms and a place that uses them,
;; so that (incf (aref v (f))) calls f once.
(defun %place-parts (place)
  (cond ((symbolp place) (values nil place))
        ((and (consp place) (symbolp (car place))
              (not (%setf-function-p (car place)))
              (macro-function (car place)))
         (%place-parts (macroexpand-1 place)))
        ((consp place)
         (let ((bindings nil) (args nil))
           (dolist (a (cdr place))
             (if (or (constantp a) (and (symbolp a) (not (keywordp a))))
                 (push a args)
                 (let ((g (gensym)))
                   (push (list g a) bindings)
                   (push g args))))
           (values (nreverse bindings) (cons (car place) (nreverse args)))))
        (t (values nil place))))

(defmacro incf (place &optional (delta 1))
  (multiple-value-bind (b p) (%place-parts place)
    `(let* ,b (setf ,p (+ ,p ,delta)))))

(defmacro decf (place &optional (delta 1))
  (multiple-value-bind (b p) (%place-parts place)
    `(let* ,b (setf ,p (- ,p ,delta)))))

(defmacro push (item place)
  (multiple-value-bind (b p) (%place-parts place)
    (let ((g (gensym)))
      `(let* ((,g ,item) ,@b) (setf ,p (cons ,g ,p))))))

(defmacro pushnew (item place &rest keys)
  (multiple-value-bind (b p) (%place-parts place)
    (let ((g (gensym)))
      `(let* ((,g ,item) ,@b) (setf ,p (adjoin ,g ,p ,@keys))))))

(defmacro pop (place)
  (multiple-value-bind (b p) (%place-parts place)
    (let ((g (gensym)))
      `(let* (,@b (,g ,p)) (prog1 (car ,g) (setf ,p (cdr ,g)))))))

(defmacro remf (place indicator)
  (multiple-value-bind (b p) (%place-parts place)
    (let ((new (gensym)) (found (gensym)))
      `(let* ,b
         (multiple-value-bind (,new ,found) (%remf ,p ,indicator)
           (setf ,p ,new)
           ,found)))))

(defmacro psetf (&rest pairs)
  (let ((bindings nil) (sets nil))
    (do ((p pairs (cddr p))) ((null p))
      (let ((g (gensym)))
        (push (list g (cadr p)) bindings)
        (push `(setf ,(car p) ,g) sets)))
    `(let ,(nreverse bindings) ,@(nreverse sets) nil)))

(defmacro rotatef (&rest places)
  (when places
    (let ((temps (mapcar (lambda (p) (declare (ignore p)) (gensym)) places)))
      `(let ,(mapcar #'list temps places)
         ,@(mapcar (lambda (p g) `(setf ,p ,g)) places (append (cdr temps) (list (car temps))))
         nil))))

(defmacro shiftf (&rest args)
  (let* ((places (butlast args)) (new (car (last args)))
         (temps (mapcar (lambda (p) (declare (ignore p)) (gensym)) places)))
    `(let ,(mapcar #'list temps places)
       ,@(mapcar (lambda (p v) `(setf ,p ,v)) places (append (cdr temps) (list new)))
       ,(car temps))))

(defmacro define-modify-macro (name lambda-list function &optional doc)
  (declare (ignore doc))
  (let ((args (remove-if (lambda (x) (member x '(&optional &rest &key))) lambda-list)))
    `(defmacro ,name (place ,@lambda-list)
       (multiple-value-bind (b p) (%place-parts place)
         (list 'let* b (list 'setf p (list* ',function p (list ,@(mapcar (lambda (a) (if (consp a) (car a) a)) args)))))))))

(defmacro defsetf (name &rest rest)
  (if (and rest (listp (car rest)) (cdr rest))
      ;; long form: (defsetf name lambda-list (store) body...)
      (destructuring-bind (lambda-list (store) &body body) rest
        `(progn (%set-setf-expander ',name
                  (lambda (%args %value)
                    (destructuring-bind ,lambda-list %args
                      (let ((,store %value)) ,@body))))
                ',name))
      ;; short form: (defsetf name updater)
      `(progn (defun (setf ,name) (value &rest args)
                (apply #',(car rest) (append args (list value))))
              ',name)))

;; accessors and their setf functions
(defun first (x) (car x))
(defun second (x) (car (cdr x)))
(defun third (x) (car (cddr x)))
(defun fourth (x) (nth 3 x))
(defun fifth (x) (nth 4 x))
(defun sixth (x) (nth 5 x))
(defun seventh (x) (nth 6 x))
(defun eighth (x) (nth 7 x))
(defun ninth (x) (nth 8 x))
(defun tenth (x) (nth 9 x))
(defun rest (x) (cdr x))
(defun caar (x) (car (car x)))
(defun cadr (x) (car (cdr x)))
(defun cdar (x) (cdr (car x)))
(defun cddr (x) (cdr (cdr x)))
(defun caaar (x) (car (car (car x))))
(defun caadr (x) (car (car (cdr x))))
(defun cadar (x) (car (cdr (car x))))
(defun caddr (x) (car (cdr (cdr x))))
(defun cdaar (x) (cdr (car (car x))))
(defun cdadr (x) (cdr (car (cdr x))))
(defun cddar (x) (cdr (cdr (car x))))
(defun cdddr (x) (cdr (cdr (cdr x))))
(defun cadddr (x) (car (cdddr x)))
(defun cddddr (x) (cdr (cdddr x)))
(defun (setf second) (v x) (setf (car (cdr x)) v))
(defun (setf third) (v x) (setf (car (cddr x)) v))
(defun (setf fourth) (v x) (setf (nth 3 x) v))
(defun (setf fifth) (v x) (setf (nth 4 x) v))
(defun (setf caar) (v x) (setf (car (car x)) v))
(defun (setf cadr) (v x) (setf (car (cdr x)) v))
(defun (setf cdar) (v x) (setf (cdr (car x)) v))
(defun (setf cddr) (v x) (setf (cdr (cdr x)) v))
(defun (setf caddr) (v x) (setf (car (cddr x)) v))
(defun (setf cdddr) (v x) (setf (cdr (cddr x)) v))

;;; ---- conditions ----

(defmacro ignore-errors (&body body)
  `(handler-case (progn ,@body)
     (error (c) (values nil c))))

(defun warn (datum &rest args)
  (let ((c (if (typep datum 'condition)
               datum
               (if (stringp datum)
                   (make-condition 'simple-warning :format-control datum :format-arguments args)
                   (apply #'make-condition datum args)))))
    (restart-case
        (progn
          (signal c)
          (format *error-output* "~&WARNING: ~A~%" c))
      (muffle-warning () nil))
    nil))

(defun cerror (continue-format datum &rest args)
  (restart-case (apply #'error datum args)
    (continue ()
      :report (lambda (s) (apply #'format s continue-format args))
      nil)))

(defmacro with-simple-restart ((name format &rest args) &body body)
  (declare (ignore format args))
  `(restart-case (progn ,@body)
     (,name () (values nil t))))

(defun continue (&optional condition)
  (let ((r (find-restart 'continue condition))) (when r (invoke-restart r))))
(defun abort (&optional condition)
  (let ((r (find-restart 'abort condition)))
    (if r (invoke-restart r) (error "ABORT: there is no abort restart"))))
(defun muffle-warning (&optional condition)
  (let ((r (find-restart 'muffle-warning condition))) (when r (invoke-restart r))))
(defun use-value (value &optional condition)
  (let ((r (find-restart 'use-value condition))) (when r (invoke-restart r value))))
(defun store-value (value &optional condition)
  (let ((r (find-restart 'store-value condition))) (when r (invoke-restart r value))))

(defmacro assert (test &optional places datum &rest args)
  (declare (ignore places))
  `(unless ,test
     ,(if datum
          `(error ,datum ,@args)
          `(error "The assertion ~S failed." ',test))))

(defmacro check-type (place type &optional string)
  (let ((g (gensym)))
    `(let ((,g ,place))
       (unless (typep ,g ',type)
         (error 'simple-type-error
                :datum ,g :expected-type ',type
                :format-control "The value of ~S is ~S, which is not ~A."
                :format-arguments (list ',place ,g ,(or string `(format nil "of type ~S" ',type))))))))

(defun simple-condition-format-control (c) (slot-value c 'format-control))
(defun simple-condition-format-arguments (c) (slot-value c 'format-arguments))
(defun type-error-datum (c) (slot-value c 'datum))
(defun type-error-expected-type (c) (slot-value c 'expected-type))
(defun cell-error-name (c) (slot-value c 'name))
(defun unbound-slot-instance (c) (slot-value c 'instance))
(defun arithmetic-error-operation (c) (slot-value c 'operation))
(defun arithmetic-error-operands (c) (slot-value c 'operands))
(defun stream-error-stream (c) (slot-value c 'stream))
(defun file-error-pathname (c) (slot-value c 'pathname))
(defun package-error-package (c) (slot-value c 'package))

;;; ---- CLOS ----

(defun %slot-spec (spec)
  ;; -> (name initargs initfn allocation) plus readers/writers/accessors
  (if (symbolp spec)
      (values (list spec nil nil nil) nil nil)
      (let ((name (car spec)) (initargs nil) (initform nil) (has-init nil)
            (alloc nil) (readers nil) (writers nil))
        (do ((o (cdr spec) (cddr o))) ((null o))
          (case (car o)
            (:initarg (push (cadr o) initargs))
            (:initform (setq initform (cadr o) has-init t))
            (:allocation (setq alloc (cadr o)))
            (:reader (push (cadr o) readers))
            (:writer (push (cadr o) writers))
            (:accessor (push (cadr o) readers) (push `(setf ,(cadr o)) writers))))
        (values `(list ',name ',(nreverse initargs)
                       ,(if has-init `(lambda () ,initform) nil)
                       ,alloc)
                readers writers))))

(defun %accessor-methods (class slot readers writers)
  (append
   (mapcar (lambda (r) `(defmethod ,r ((object ,class)) (slot-value object ',slot))) readers)
   (mapcar (lambda (w) `(defmethod ,w (value (object ,class)) (setf (slot-value object ',slot) value))) writers)))

(defun %class-options (options)
  (let ((initargs nil) (report nil))
    (dolist (o options)
      (case (car o)
        (:default-initargs
         (do ((p (cdr o) (cddr p))) ((null p))
           (setq initargs (append initargs (list `',(car p) `(lambda () ,(cadr p)))))))
        (:report
         (setq report (if (stringp (cadr o)) (cadr o) `(function ,(cadr o)))))))
    (values `(list ,@initargs) report)))

(defun %expand-class (name supers slots options kind)
  (let ((specs nil) (methods nil))
    (dolist (s slots)
      (multiple-value-bind (spec readers writers) (%slot-spec s)
        (push spec specs)
        (setq methods (append methods (%accessor-methods name (if (consp s) (car s) s) readers writers)))))
    (multiple-value-bind (initargs report) (%class-options options)
      `(progn
         (%defclass ',name ',supers (list ,@(nreverse specs)) ,kind ,report ,initargs)
         ,@methods
         (find-class ',name)))))

(defmacro defclass (name supers slots &rest options)
  (%expand-class name supers slots options 1))

(defmacro define-condition (name supers slots &rest options)
  `(progn ,(%expand-class name (or supers '(condition)) slots options 3) ',name))

(defun %method-lambda-list (args)
  ;; -> (values plain-lambda-list specializer-forms)
  (let ((plain nil) (specs nil) (required t))
    (dolist (a args)
      (cond ((member a '(&optional &rest &key &aux &body &allow-other-keys))
             (setq required nil) (push a plain))
            ((and required (consp a))
             (push (car a) plain)
             (let ((s (cadr a)))
               (push (if (and (consp s) (eq (car s) 'eql)) `(list 'eql ,(cadr s)) `',s) specs)))
            (required (push a plain) (push ''t specs))
            (t (push a plain))))
    (values (nreverse plain) (nreverse specs))))

(defmacro defmethod (name &rest rest)
  (let ((qualifiers nil))
    (do () ((not (and rest (not (listp (car rest))))))
      (push (pop rest) qualifiers))
    (destructuring-bind (args &body body) rest
      (multiple-value-bind (plain specs) (%method-lambda-list args)
        (let ((block-name (if (consp name) (cadr name) name)))
          ;; methods accept any keys the generic function allows
          (when (and (member '&key plain) (not (member '&allow-other-keys plain)))
            (setq plain (append plain '(&allow-other-keys))))
          (when (and (not (member '&key plain)) (not (member '&rest plain)))
            (setq plain (append plain '(&rest %ignore))))
          `(%defmethod ',name ',(nreverse qualifiers) (list ,@specs)
                       (lambda ,plain
                         (declare (ignorable ,@(remove-if (lambda (x) (or (consp x) (member x '(&optional &rest &key &aux &body &allow-other-keys)))) plain)))
                         (block ,block-name ,@body))))))))

(defmacro defgeneric (name lambda-list &rest options)
  `(progn
     (ensure-generic-function ',name ',lambda-list)
     ,@(mapcar (lambda (o) `(defmethod ,name ,@(cdr o)))
               (remove-if-not (lambda (o) (and (consp o) (eq (car o) :method))) options))
     (fdefinition ',name)))

(defmacro with-slots (slots instance &body body)
  (let ((g (gensym)))
    `(let ((,g ,instance))
       (symbol-macrolet ,(mapcar (lambda (s)
                                   (if (consp s)
                                       `(,(car s) (slot-value ,g ',(cadr s)))
                                       `(,s (slot-value ,g ',s))))
                                 slots)
         ,@body))))

(defmacro with-accessors (bindings instance &body body)
  (let ((g (gensym)))
    `(let ((,g ,instance))
       (symbol-macrolet ,(mapcar (lambda (b) `(,(car b) (,(cadr b) ,g))) bindings)
         ,@body))))

(defmacro print-unreadable-object ((object stream &key type identity) &body body)
  `(%print-unreadable ,object ,stream ,type ,identity
                      ,(if body `(lambda (,stream) (declare (ignorable ,stream)) ,@body) nil)))

(defgeneric shared-initialize (instance slot-names &rest initargs))
(defmethod shared-initialize ((instance t) slot-names &rest initargs)
  (declare (ignore slot-names))
  (apply #'%default-initialize instance initargs))

(defgeneric describe-object (object stream))
(defmethod describe-object ((object t) stream)
  (format stream "~S~%  [~(~A~)]~%" object (type-of object))
  (when (typep object '(or standard-object structure-object condition))
    (dolist (s (%class-slot-names (class-of object)))
      (format stream "  ~A = ~:[#<unbound>~;~:*~S~]~%" s
              (if (slot-boundp object s) (list (slot-value object s)) nil)))))
(defun describe (object &optional (stream *standard-output*))
  (describe-object object (if (eq stream t) *standard-output* stream))
  (values))

(defun make-instances-obsolete (class) class)
(defmacro defstruct (name-and-options &rest slots)
  (let* ((name (if (consp name-and-options) (car name-and-options) name-and-options))
         (options (if (consp name-and-options) (cdr name-and-options) nil))
         (conc-name (concatenate 'string (symbol-name name) "-"))
         (constructors nil) (default-constructor t)
         (predicate (intern (concatenate 'string (symbol-name name) "-P")))
         (copier (intern (concatenate 'string "COPY-" (symbol-name name))))
         (include nil) (print-function nil) (print-object nil))
    (dolist (o options)
      (let ((key (if (consp o) (car o) o)) (args (if (consp o) (cdr o) nil)))
        (case key
          (:conc-name (setq conc-name (if (car args) (string (car args)) "")))
          (:constructor
           (cond ((null args))
                 ((null (car args)) (setq default-constructor nil))
                 (t (setq default-constructor nil) (push args constructors))))
          (:predicate (setq predicate (car args)))
          (:copier (setq copier (car args)))
          (:include (setq include (car args)))
          (:print-function (setq print-function (car args)))
          (:print-object (setq print-object (car args))))))
    (when (stringp (car slots)) (pop slots))
    (let* ((parent-slots (if include (%struct-slot-specs include) nil))
           (own (mapcar (lambda (s) (if (consp s) s (list s nil))) slots))
           (all (append parent-slots own))
           (names (mapcar #'car all))
           (index 0))
      `(progn
         (%defclass ',name ',(if include (list include) nil)
                    (list ,@(mapcar (lambda (s) `(list ',(car s) nil nil nil)) own))
                    2 nil nil)
         (setf (get ',name '%struct-slots) ',all)
         ,@(when default-constructor
             `((defun ,(intern (concatenate 'string "MAKE-" (symbol-name name)))
                   (&key ,@(mapcar (lambda (s) (list (car s) (cadr s))) all))
                 (%make-struct ',name ,@names))))
         ,@(mapcar (lambda (c)
                     (destructuring-bind (cname &optional (lambda-list nil ll-p)) c
                       (if ll-p
                           `(defun ,cname ,lambda-list
                              (%make-struct ',name
                                            ,@(mapcar (lambda (n)
                                                        (if (%lambda-list-binds lambda-list n)
                                                            n
                                                            (cadr (assoc n all))))
                                                      names)))
                           `(defun ,cname (&key ,@(mapcar (lambda (s) (list (car s) (cadr s))) all))
                              (%make-struct ',name ,@names)))))
                   constructors)
         ,@(when predicate
             `((defun ,predicate (object) (typep object ',name))))
         ,@(when copier
             `((defun ,copier (object) (%copy-instance object))))
         ,@(mapcan (lambda (s)
                     (let ((accessor (intern (concatenate 'string conc-name (symbol-name (car s)))))
                           (i index))
                       (incf index)
                       `((defun ,accessor (object) (%sref object ',name ,i))
                         (defun (setf ,accessor) (value object) (%set-sref value object ',name ,i)))))
                   all)
         ,@(when print-function
             `((defmethod print-object ((object ,name) stream)
                 (funcall #',print-function object stream 0))))
         ,@(when print-object
             `((defmethod print-object ((object ,name) stream)
                 (funcall #',print-object object stream))))
         ',name))))

(defun %struct-slot-specs (name) (get name '%struct-slots))
(defun %lambda-list-binds (lambda-list name)
  (some (lambda (x) (or (eq x name) (and (consp x) (eq (car x) name)))) lambda-list))

;;; ---- streams ----

(defmacro with-open-stream ((var stream) &body body)
  `(let ((,var ,stream))
     (unwind-protect (progn ,@body)
       (close ,var))))

(defmacro with-open-file ((var path &rest options) &body body)
  `(let ((,var (open ,path ,@options)))
     (unwind-protect (progn ,@body)
       (when ,var (close ,var)))))

(defmacro with-output-to-string ((var &optional string &key element-type) &body body)
  (declare (ignore element-type))
  (if string
      `(let ((,var (make-string-output-stream)))
         (unwind-protect (progn ,@body)
           (let ((s (get-output-stream-string ,var)))
             (dotimes (i (length s)) (vector-push-extend (char s i) ,string)))))
      `(let ((,var (make-string-output-stream)))
         ,@body
         (get-output-stream-string ,var))))

(defmacro with-input-from-string ((var string &key (start 0) end index) &body body)
  (declare (ignore index))
  `(let ((,var (make-string-input-stream ,string ,start ,end)))
     ,@body))

(defmacro with-standard-io-syntax (&body body)
  `(let ((*print-escape* t) (*print-base* 10) (*read-base* 10) (*print-readably* nil))
     ,@body))

(defun y-or-n-p (&optional format &rest args)
  (loop
    (when format (apply #'format *query-io* format args))
    (format *query-io* " (y or n) ")
    (finish-output)
    (let ((line (string-trim " " (or (read-line *standard-input* nil) "n"))))
      (cond ((string-equal line "y") (return t))
            ((string-equal line "n") (return nil))))))
(defun yes-or-no-p (&optional format &rest args)
  (loop
    (when format (apply #'format *query-io* format args))
    (format *query-io* " (yes or no) ")
    (finish-output)
    (let ((line (string-trim " " (or (read-line *standard-input* nil) "no"))))
      (cond ((string-equal line "yes") (return t))
            ((string-equal line "no") (return nil))))))

(defun write-sequence (seq stream &key (start 0) end)
  (let ((s (subseq seq start end)))
    (if (stringp s) (write-string s stream) (map nil (lambda (c) (write-char c stream)) s))
    seq))

(defun read-sequence (seq stream &key (start 0) end)
  (let ((end (or end (length seq))))
    (do ((i start (1+ i))) ((>= i end) i)
      (let ((c (read-char stream nil nil)))
        (unless c (return i))
        (setf (elt seq i) c)))))

;; pathnames are strings here
(defun pathname (x) (if (streamp x) (namestring x) (string x)))
(defun namestring (x) (if (stringp x) x (princ-to-string x)))
(defun pathnamep (x) (stringp x))
(defun merge-pathnames (a &optional b) (declare (ignore b)) (string a))
(defun pathname-name (p)
  (let* ((s (string p)) (slash (position #\/ s :from-end t))
         (base (subseq s (if slash (1+ slash) 0))) (dot (position #\. base :from-end t)))
    (if (and dot (> dot 0)) (subseq base 0 dot) base)))
(defun pathname-type (p)
  (let* ((s (string p)) (slash (position #\/ s :from-end t))
         (base (subseq s (if slash (1+ slash) 0))) (dot (position #\. base :from-end t)))
    (if (and dot (> dot 0)) (subseq base (1+ dot)) nil)))
(defun pathname-directory (p)
  (let* ((s (string p)) (slash (position #\/ s :from-end t)))
    (if slash (cons (if (eql (char s 0) #\/) :absolute :relative) (%split-string (subseq s 0 slash) #\/)) nil)))
(defun %split-string (s ch)
  (let ((parts nil) (start 0))
    (dotimes (i (length s))
      (when (char= (char s i) ch)
        (when (> i start) (push (subseq s start i) parts))
        (setq start (1+ i))))
    (when (< start (length s)) (push (subseq s start) parts))
    (nreverse parts)))
(defun make-pathname (&key directory name type defaults)
  (declare (ignore defaults))
  (format nil "~@[~{/~A~}/~]~@[~A~]~@[.~A~]"
          (if (consp directory) (cdr directory) nil) name type))
(defun file-namestring (p) (let ((n (pathname-name p)) (ty (pathname-type p))) (if ty (format nil "~A.~A" n ty) n)))
(defun directory-namestring (p)
  (let* ((s (string p)) (slash (position #\/ s :from-end t))) (if slash (subseq s 0 (1+ slash)) "")))
(defun user-homedir-pathname () (concatenate 'string (or (getenv "HOME") "/") "/"))

;;; ---- misc ----

(defmacro time (form)
  (let ((start (gensym)) (run (gensym)))
    `(let ((,start (get-internal-real-time)) (,run (get-internal-run-time)))
       (multiple-value-prog1 ,form
         (format *trace-output* "~&Evaluation took:~%  ~,3F seconds of real time~%  ~,3F seconds of total run time~%"
                 (/ (- (get-internal-real-time) ,start) 1000000.0)
                 (/ (- (get-internal-run-time) ,run) 1000000.0))))))

(defvar *%traced* nil)
(defmacro trace (&rest names)
  `(progn
     ,@(mapcar (lambda (name)
                 `(unless (assoc ',name *%traced*)
                    (let ((old (fdefinition ',name)) (depth 0))
                      (push (cons ',name old) *%traced*)
                      (setf (fdefinition ',name)
                            (lambda (&rest args)
                              (format *trace-output* "~&~vT~D: ~S~%" (* 2 depth) depth (cons ',name args))
                              (incf depth)
                              (let ((results (multiple-value-list (unwind-protect (apply old args) (decf depth)))))
                                (format *trace-output* "~&~vT~D: ~S returned~{ ~S~}~%" (* 2 depth) depth ',name results)
                                (values-list results)))))))
               names)
     ',names))
(defmacro untrace (&rest names)
  `(progn
     ,@(mapcar (lambda (name)
                 `(let ((e (assoc ',name *%traced*)))
                    (when e
                      (setf (fdefinition ',name) (cdr e))
                      (setq *%traced* (remove e *%traced*)))))
               (or names (mapcar #'car *%traced*)))
     t))
(defmacro step (form) form)
(defun break (&optional (format "break") &rest args)
  (format *error-output* "~&BREAK: ~?~%" format args)
  nil)

(defun function-lambda-expression (f) (declare (ignore f)) (values nil t nil))
(defun apropos-list (string &optional package)
  (declare (ignore package string))
  nil)
(defun apropos (string &optional package) (declare (ignore string package)) (values))
(defun disassemble (f)
  (format t "~&; ~S is interpreted: there is no machine code to show.~%" f)
  nil)

(defun string-concat (&rest strings) (apply #'concatenate 'string strings))

(defun coerce (x type)
  (cond ((typep x type) x)
        ((member type '(list cons)) (map 'list #'identity x))
        ((member type '(vector simple-vector array)) (map 'vector #'identity x))
        ((and (consp type) (member (car type) '(vector simple-vector array simple-array))) (map 'vector #'identity x))
        ((or (member type '(string simple-string base-string))
             (and (consp type) (member (car type) '(string simple-string))))
         (if (characterp x) (string x) (map 'string #'identity x)))
        ((member type '(float single-float double-float short-float long-float)) (float x))
        ((eq type 'character) (character x))
        ((eq type 'function) (if (symbolp x) (fdefinition x) (eval `(function ,x))))
        ((eq type 't) x)
        (t (error 'type-error :datum x :expected-type type))))

(defun character (x)
  (cond ((characterp x) x)
        ((and (stringp x) (= (length x) 1)) (char x 0))
        ((and (symbolp x) (= (length (symbol-name x)) 1)) (char (symbol-name x) 0))
        (t (error 'type-error :datum x :expected-type 'character))))

(defun boole (op a b)
  (declare (ignore op))
  (logand a b))
(defun byte (size position) (cons size position))
(defun byte-size (b) (car b))
(defun byte-position (b) (cdr b))
(defun ldb (b n) (logand (ash n (- (cdr b))) (1- (ash 1 (car b)))))
(defun dpb (new b n)
  (let ((mask (ash (1- (ash 1 (car b))) (cdr b))))
    (logior (logand n (lognot mask)) (logand (ash new (cdr b)) mask))))
(defun (setf ldb) (v b n) (declare (ignore v b n)) (error "SETF of LDB is not supported"))
(defun logandc1 (a b) (logand (lognot a) b))
(defun logandc2 (a b) (logand a (lognot b)))
(defun logorc1 (a b) (logior (lognot a) b))
(defun logorc2 (a b) (logior a (lognot b)))
(defun lognand (a b) (lognot (logand a b)))
(defun lognor (a b) (lognot (logior a b)))
(defun logeqv (&rest xs) (lognot (apply #'logxor xs)))
(defun cis (x) (declare (ignore x)) (error "complex numbers are not supported"))
(defun conjugate (x) x)
(defun realpart (x) x)
(defun imagpart (x) (declare (ignore x)) 0)
(defun phase (x) (if (minusp x) pi 0))
(defun float-sign (x &optional (y 1.0)) (if (minusp x) (- (abs y)) (abs y)))
(defun float-digits (x) (declare (ignore x)) 53)
(defun float-precision (x) (declare (ignore x)) 53)
(defun float-radix (x) (declare (ignore x)) 2)
(defun integer-decode-float (x)
  (if (zerop x) (values 0 0 1)
      (let* ((r (rational (abs x))) (e 0))
        (loop while (>= r (expt 2 53)) do (setq r (/ r 2)) (incf e))
        (loop while (< r (expt 2 52)) do (setq r (* r 2)) (decf e))
        (values (floor r) e (if (minusp x) -1 1)))))
(defun decode-float (x)
  (multiple-value-bind (m e s) (integer-decode-float x)
    (if (zerop m) (values 0.0 0 1.0)
        (values (float (/ m (expt 2 53))) (+ e 53) (float s)))))
(defun scale-float (x n) (* x (expt 2.0 n)))

(defun string-to-list (s) (coerce s 'list))

;;; ---- LOOP ----

(defvar *%loop-tokens*)
(defun %loop-kw-p (x name)
  (and (symbolp x) (not (null x)) (string= (symbol-name x) name)))
(defun %loop-peek () (car *%loop-tokens*))
(defun %loop-next () (pop *%loop-tokens*))
(defun %loop-is (&rest names)
  (let ((x (%loop-peek)))
    (and (symbolp x) x (member (symbol-name x) names :test #'string=))))
(defun %loop-expect (&rest names)
  (unless (apply #'%loop-is names)
    (error "LOOP: expected ~{~A~^ or ~} but found ~S" names (%loop-peek)))
  (%loop-next))

;; destructuring for loop variables: returns list of (var) and setq forms
(defun %loop-vars (pattern)
  (cond ((null pattern) nil)
        ((symbolp pattern) (list pattern))
        ((consp pattern) (append (%loop-vars (car pattern)) (%loop-vars (cdr pattern))))))
(defun %loop-destructure (pattern value)
  ;; -> list of (setq var form) for a pattern against a value form
  (cond ((null pattern) nil)
        ((symbolp pattern) (list `(setq ,pattern ,value)))
        (t (let ((g (gensym)))
             (list `(let ((,g ,value))
                      ,@(%loop-destructure (car pattern) `(car ,g))
                      ,@(%loop-destructure (cdr pattern) `(cdr ,g))))))))

(defmacro loop (&rest body)
  (if (every #'listp body)
      ;; simple loop
      (let ((top (gensym)))
        `(block nil (tagbody ,top ,@body (go ,top))))
      (%expand-loop body)))

(defun %expand-loop (tokens)
  (let ((*%loop-tokens* tokens)
        (name nil)
        (vars nil)          ; (var init) bindings, in order
        (prologue nil)      ; initially forms
        (pre-tests nil)     ; termination tests before the body: (when test (go end))
        (body nil)          ; body forms
        (steps nil)         ; forms run after the body (variable stepping + tests)
        (epilogue nil)      ; finally forms
        (result-var nil)    ; default accumulation variable
        (result-form nil)
        (end-tag (gensym "END"))
        (top-tag (gensym "TOP")))
    (labels ((add-var (var init) (setq vars (append vars (list (list var init)))))
             (acc-var (into kind)
               (or into
                   (or result-var
                       (progn (setq result-var (gensym "ACC"))
                              (add-var result-var (case kind ((sum count) 0) (t nil)))
                              (setq result-form result-var)
                              result-var))))
             (parse-for ()
               (let ((var (%loop-next)))
                 ;; optional type spec
                 (when (%loop-is "FIXNUM" "INTEGER" "FLOAT" "T" "OF-TYPE")
                   (when (%loop-is "OF-TYPE") (%loop-next))
                   (%loop-next))
                 (cond
                   ((%loop-is "IN" "ON")
                    (let* ((on (%loop-is "ON")) (l (gensym "L")) (by 'cdr))
                      (%loop-next)
                      (let ((form (%loop-next)))
                        (when (%loop-is "BY") (%loop-next) (setq by (%loop-next)))
                        (add-var l form)
                        (dolist (v (%loop-vars var)) (add-var v nil))
                        (setq pre-tests (append pre-tests
                                                `((when (atom ,l) (go ,end-tag))
                                                  ,@(%loop-destructure var (if on l `(car ,l))))))
                        (setq steps (append steps `((setq ,l (funcall ,(if (and (consp by) (member (car by) '(function quote))) by `#',by) ,l))))))))
                   ((%loop-is "ACROSS")
                    (%loop-next)
                    (let ((v (gensym "V")) (i (gensym "I")))
                      (add-var v (%loop-next))
                      (add-var i 0)
                      (dolist (x (%loop-vars var)) (add-var x nil))
                      (setq pre-tests (append pre-tests
                                              `((when (>= ,i (length ,v)) (go ,end-tag))
                                                ,@(%loop-destructure var `(aref ,v ,i)))))
                      (setq steps (append steps `((setq ,i (1+ ,i)))))))
                   ((%loop-is "=")
                    (%loop-next)
                    (let ((init (%loop-next)))
                      (dolist (x (%loop-vars var)) (add-var x nil))
                      (if (%loop-is "THEN")
                          (let ((then (progn (%loop-next) (%loop-next))) (first (gensym "FIRST")))
                            (add-var first t)
                            (setq pre-tests (append pre-tests
                                                    `((if ,first
                                                          (progn ,@(%loop-destructure var init) (setq ,first nil))
                                                          (progn ,@(%loop-destructure var then)))))))
                          (setq pre-tests (append pre-tests (%loop-destructure var init))))))
                   ((%loop-is "BEING")
                    (%loop-next)
                    (%loop-expect "THE" "EACH")
                    (let ((kind (symbol-name (%loop-next))) (h (gensym "H")) (e (gensym "E")) (other nil))
                      (%loop-expect "IN" "OF")
                      (add-var e nil)
                      (add-var h nil)
                      (let ((form (%loop-next)))
                        (when (%loop-is "USING")
                          (%loop-next)
                          (setq other (cadr (%loop-next))))
                        (cond
                          ((member kind '("HASH-KEY" "HASH-KEYS" "HASH-VALUE" "HASH-VALUES") :test #'string=)
                           (let ((keys (member kind '("HASH-KEY" "HASH-KEYS") :test #'string=)))
                             (setq vars (append vars `((,h (%hash-entries ,form)))))
                             (dolist (x (%loop-vars var)) (add-var x nil))
                             (when other (add-var other nil))
                             (setq pre-tests
                                   (append pre-tests
                                           `((when (null ,h) (go ,end-tag))
                                             (setq ,e (car ,h))
                                             ,@(%loop-destructure var (if keys `(car ,e) `(cdr ,e)))
                                             ,@(when other `((setq ,other ,(if keys `(cdr ,e) `(car ,e))))))))
                             (setq steps (append steps `((setq ,h (cdr ,h)))))))
                          (t (error "LOOP: unsupported BEING clause ~A" kind))))))
                   (t
                    ;; arithmetic: from/upfrom/downfrom, to/upto/below/downto/above, by
                    (let ((from nil) (to nil) (by 1) (dir nil) (incl t) (has-to nil))
                      (loop
                        (cond ((%loop-is "FROM" "UPFROM") (when (%loop-is "UPFROM") (setq dir :up)) (%loop-next) (setq from (%loop-next)))
                              ((%loop-is "DOWNFROM") (%loop-next) (setq from (%loop-next) dir :down))
                              ((%loop-is "TO" "UPTO") (when (%loop-is "UPTO") (setq dir (or dir :up))) (%loop-next) (setq to (%loop-next) has-to t))
                              ((%loop-is "BELOW") (%loop-next) (setq to (%loop-next) has-to t incl nil dir (or dir :up)))
                              ((%loop-is "DOWNTO") (%loop-next) (setq to (%loop-next) has-to t dir :down))
                              ((%loop-is "ABOVE") (%loop-next) (setq to (%loop-next) has-to t incl nil dir :down))
                              ((%loop-is "BY") (%loop-next) (setq by (%loop-next)))
                              (t (return))))
                      (let ((down (eq dir :down)) (lim (gensym "LIM")) (step (gensym "BY")))
                        (add-var var (or from 0))
                        (add-var step by)
                        (when has-to
                          (add-var lim to)
                          (setq pre-tests (append pre-tests
                                                  `((when (,(if down (if incl '< '<=) (if incl '> '>=)) ,var ,lim) (go ,end-tag))))))
                        (setq steps (append steps `((setq ,var (,(if down '- '+) ,var ,step)))))))))))
             (parse-condition-clause ()
               ;; a clause after when/if/unless, possibly joined with AND, with ELSE
               (let ((forms nil))
                 (push (parse-action) forms)
                 (do () ((not (%loop-is "AND"))) (%loop-next) (push (parse-action) forms))
                 `(progn ,@(nreverse forms))))
             (parse-action ()
               (cond
                 ((%loop-is "DO" "DOING")
                  (%loop-next)
                  (let ((forms nil))
                    (do () ((not (and *%loop-tokens* (consp (%loop-peek)))))
                      (push (%loop-next) forms))
                    `(progn ,@(nreverse forms))))
                 ((%loop-is "RETURN")
                  (%loop-next)
                  (if (%loop-is "IT") (progn (%loop-next) `(return-from ,name %it))
                      `(return-from ,name ,(%loop-next))))
                 ((%loop-is "COLLECT" "COLLECTING" "APPEND" "APPENDING" "NCONC" "NCONCING")
                  (let* ((kw (symbol-name (%loop-next)))
                         (form (%loop-next))
                         (into (when (%loop-is "INTO") (%loop-next) (%loop-next)))
                         (var (acc-var into 'collect)))
                    (when (and into (not (assoc into vars))) (add-var into nil))
                    (let ((tail (gensym "TAIL")))
                      (add-var tail nil)
                      (let ((new (cond ((member kw '("COLLECT" "COLLECTING") :test #'string=) `(list ,form))
                                       ((member kw '("APPEND" "APPENDING") :test #'string=) `(copy-list ,form))
                                       (t form))))
                        `(let ((%new ,new))
                           (when %new
                             (if ,tail (rplacd ,tail %new) (setq ,var %new))
                             (setq ,tail (last %new))))))))
                 ((%loop-is "SUM" "SUMMING" "COUNT" "COUNTING" "MAXIMIZE" "MAXIMIZING" "MINIMIZE" "MINIMIZING")
                  (let* ((kw (symbol-name (%loop-next)))
                         (form (%loop-next))
                         (into (progn
                                 (when (%loop-is "FIXNUM" "INTEGER" "FLOAT" "OF-TYPE")
                                   (when (%loop-is "OF-TYPE") (%loop-next)) (%loop-next))
                                 (when (%loop-is "INTO") (%loop-next) (%loop-next))))
                         (kind (cond ((member kw '("SUM" "SUMMING") :test #'string=) 'sum)
                                     ((member kw '("COUNT" "COUNTING") :test #'string=) 'count)
                                     ((member kw '("MAXIMIZE" "MAXIMIZING") :test #'string=) 'max)
                                     (t 'min)))
                         (var (acc-var into kind)))
                    (when (and into (not (assoc into vars))) (add-var into (if (member kind '(sum count)) 0 nil)))
                    (case kind
                      (sum `(setq ,var (+ ,var ,form)))
                      (count `(when ,form (setq ,var (1+ ,var))))
                      (max `(let ((%v ,form)) (when (or (null ,var) (> %v ,var)) (setq ,var %v))))
                      (min `(let ((%v ,form)) (when (or (null ,var) (< %v ,var)) (setq ,var %v)))))))
                 ((%loop-is "WHEN" "IF" "UNLESS")
                  (let* ((neg (%loop-is "UNLESS")) (test (progn (%loop-next) (%loop-next)))
                         (then (parse-condition-clause))
                         (else (when (%loop-is "ELSE") (%loop-next) (parse-condition-clause))))
                    (when (%loop-is "END") (%loop-next))
                    `(let ((%it ,test))
                       (declare (ignorable %it))
                       (if ,(if neg '(not %it) '%it) ,then ,else))))
                 (t (error "LOOP: unknown clause ~S" (%loop-peek))))))
      (when (%loop-is "NAMED") (%loop-next) (setq name (%loop-next)))
      (do () ((null *%loop-tokens*))
        (cond
          ((%loop-is "FOR" "AS")
           (%loop-next)
           (parse-for)
           (do () ((not (%loop-is "AND"))) (%loop-next) (parse-for)))
          ((%loop-is "WITH")
           (%loop-next)
           (loop
             (let ((var (%loop-next)))
               (when (%loop-is "FIXNUM" "INTEGER" "FLOAT" "T" "OF-TYPE")
                 (when (%loop-is "OF-TYPE") (%loop-next)) (%loop-next))
               (if (%loop-is "=")
                   (progn (%loop-next)
                          (if (consp var)
                              (let ((g (gensym)))
                                (add-var g (%loop-next))
                                (dolist (x (%loop-vars var)) (add-var x nil))
                                (setq prologue (append (%loop-destructure var g) prologue)))
                              (add-var var (%loop-next))))
                   (dolist (x (%loop-vars var)) (add-var x nil))))
             (unless (%loop-is "AND") (return))
             (%loop-next)))
          ((%loop-is "REPEAT")
           (%loop-next)
           (let ((g (gensym "N")))
             (add-var g (%loop-next))
             (setq pre-tests (append pre-tests `((when (<= ,g 0) (go ,end-tag)) (setq ,g (1- ,g)))))))
          ((%loop-is "WHILE")
           (%loop-next)
           (setq body (append body `((unless ,(%loop-next) (go ,end-tag))))))
          ((%loop-is "UNTIL")
           (%loop-next)
           (setq body (append body `((when ,(%loop-next) (go ,end-tag))))))
          ((%loop-is "ALWAYS")
           (%loop-next)
           (setq result-form t)
           (setq body (append body `((unless ,(%loop-next) (return-from ,name nil))))))
          ((%loop-is "NEVER")
           (%loop-next)
           (setq result-form t)
           (setq body (append body `((when ,(%loop-next) (return-from ,name nil))))))
          ((%loop-is "THEREIS")
           (%loop-next)
           (setq body (append body `((let ((%v ,(%loop-next))) (when %v (return-from ,name %v)))))))
          ((%loop-is "INITIALLY")
           (%loop-next)
           (do () ((not (and *%loop-tokens* (consp (%loop-peek))))) (setq prologue (append prologue (list (%loop-next))))))
          ((%loop-is "FINALLY")
           (%loop-next)
           (do () ((not (and *%loop-tokens* (consp (%loop-peek))))) (setq epilogue (append epilogue (list (%loop-next))))))
          (t (setq body (append body (list (parse-action)))))))
      ;; for-clause tests run before every iteration, including the first
      `(block ,name
         (let* ,vars
           (tagbody
             ,@prologue
             ,top-tag
             ,@pre-tests
             ,@body
             ,@steps
             (go ,top-tag)
             ,end-tag
             ,@epilogue
             (return-from ,name ,result-form))))))))

;;; ---- the REPL's helpers ----

(defun %print-banner () nil)
