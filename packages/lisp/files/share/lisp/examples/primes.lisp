;;;; primes.lisp: the sieve of Eratosthenes, and a big factorial
(defun primes-below (n)
  (let ((sieve (make-array n :initial-element t)))
    (loop for i from 2 below n
          when (aref sieve i)
            collect i
            and do (loop for j from (* i i) below n by i
                         do (setf (aref sieve j) nil)))))

(format t "primes below 100: ~{~a~^ ~}~%" (primes-below 100))
(format t "there are ~:d primes below 100,000~%" (length (primes-below 100000)))
(format t "50! = ~a~%" (loop with f = 1 for i from 2 to 50 do (setf f (* f i)) finally (return f)))
