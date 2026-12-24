;; Runs as a program: imports a library found next to this file, which
;; includes a file next to itself.
(import (scheme base) (scheme write) (scheme process-context)
        (sample greeting))
(write (greet (cadr (command-line))))
(newline)
(dynamic-wind
  (lambda () #f)
  (lambda () (exit 0))
  (lambda () (display "done") (newline)))
(display "not reached")
