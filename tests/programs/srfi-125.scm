; Run with the module of SRFI 125 added.
(import (scheme base) (scheme write) (srfi 125) (srfi 128))
(define t (make-hash-table (make-default-comparator)))
(hash-table-set! t "b" 2 "a" 1 "c" 3)
(write (map (lambda (k) (hash-table-ref t k)) '("a" "b" "c")))
(newline)
(display (if (= (hash-table-size t) 3) "ok" "wrong"))
(newline)
