;;;; hello.lisp: run with  lisp /usr/share/lisp/examples/hello.lisp [name]
(defun greet (name)
  (format t "Hello, ~a!~%" name))

(greet (or (second *posix-argv*) "exs"))
