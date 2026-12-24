(define-library (sample greeting)
  (export greet)
  (import (scheme base))
  (include "greeting-body.scm"))
