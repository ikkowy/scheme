;; JSON as SRFI 180 describes it, on the natives of json.c, which read
;; tokens and write strings. Nothing here recurses on the depth of a value.

(define-library (srfi 180)
  (import (scheme base) (scheme inexact) (native))
  (export json-null? json-error? json-error-reason json-nesting-depth-limit
          json-number-of-character-limit json-generator json-fold json-read
          json-lines-read json-sequence-read json-accumulator json-write)
  (begin
    (define json-nesting-depth-limit (make-parameter +inf.0))
    (define json-number-of-character-limit (make-parameter +inf.0))

    (define (json-null? obj) (eq? obj 'null))

    (define (json-error-reason obj) (error-object-message obj))

    ;; A limit as the natives take it: an exact integer, or #f for none.
    (define (limit-of x)
      (cond ((and (exact-integer? x) (>= x 0)) x)
            ((and (real? x) (= x +inf.0)) #f)
            ((and (real? x) (>= x 0)) (exact (floor x)))
            (else (%json-fail "json: a limit must be a real number >= 0" x))))

    (define (source-of args)
      (if (null? args) (current-input-port) (car args)))

    (define (make-reader source)
      (%json-reader source
                    (limit-of (json-nesting-depth-limit))
                    (limit-of (json-number-of-character-limit))))

    (define (join pieces)
      (let ((out (open-output-string)))
        (for-each (lambda (s) (write-string s out)) (reverse pieces))
        (get-output-string out)))

    ;; A procedure that returns the next token of the reader.
    (define (tokens reader source)
      (lambda ()
        (let next ()
          (let ((t (%json-next reader)))
            (cond ((eq? t reader) (%json-supply reader (source)) (next))
                  ((pair? t) (join t))
                  (else t))))))

    (define (json-generator . args)
      (let ((source (source-of args)))
        (tokens (make-reader source) source)))

    (define (fold-tokens next proc array-start array-end object-start
                         object-end seed)
      (let loop ((seed seed) (outer '()))
        (let ((t (next)))
          (cond ((eof-object? t) seed)
                ((eq? t 'array-start)
                 (loop (array-start seed) (cons seed outer)))
                ((eq? t 'object-start)
                 (loop (object-start seed) (cons seed outer)))
                ((or (eq? t 'array-end) (eq? t 'object-end))
                 (let* ((end (if (eq? t 'array-end) array-end object-end))
                        (seed (proc (end seed) (car outer))))
                   (if (null? (cdr outer)) seed (loop seed (cdr outer)))))
                (else
                 (let ((seed (proc t seed)))
                   (if (null? outer) seed (loop seed outer))))))))

    (define (json-fold proc array-start array-end object-start object-end
                       seed . args)
      (fold-tokens (apply json-generator args) proc array-start array-end
                   object-start object-end seed))

    (define top (list 'top))

    ;; Keys and values, the last first, as an association list in order.
    (define (entries items)
      (let loop ((items items) (alist '()))
        (if (null? items)
            alist
            (loop (cddr items)
                  (cons (cons (string->symbol (cadr items)) (car items))
                        alist)))))

    (define (read-value next)
      (let ((value
             (fold-tokens next
                          (lambda (obj seed)
                            (if (eq? seed top) obj (cons obj seed)))
                          (lambda (seed) '())
                          (lambda (items) (list->vector (reverse items)))
                          (lambda (seed) '())
                          entries
                          top)))
        (if (eq? value top) (eof-object) value)))

    (define (json-read . args)
      (read-value (apply json-generator args)))

    (define (json-lines-read . args)
      (let* ((source (source-of args))
             (reader (make-reader source))
             (next (tokens reader source)))
        (lambda ()
          (let ((value (read-value next)))
            (%json-reset reader)
            value))))

    (define skip (list 'skip))

    (define (space? c)
      (memv c '(#\space #\tab #\newline #\return)))

    ;; The value of a record, or skip if it is not one JSON text.
    (define (record-value text)
      (guard (e ((json-error? e) skip))
        (let* ((port (open-input-string text))
               (value (json-read port))
               (after (peek-char port)))
          (cond ((eof-object? value) skip)
                ;; A number or literal at the end may have been cut short.
                ((and (not (or (string? value) (vector? value)
                               (list? value)))
                      (not (and (char? after) (space? after))))
                 skip)
                ((let rest ((c (read-char port)))
                   (cond ((eof-object? c) #f)
                         ((space? c) (rest (read-char port)))
                         (else #t)))
                 skip)
                (else value)))))

    (define (json-sequence-read . args)
      (let* ((source (source-of args))
             (read (if (procedure? source)
                       source
                       (lambda () (read-char source))))
             (separated #f))
        (lambda ()
          (let record ()
            (let find ((c (if separated #\x1e (read))))
              (cond ((eof-object? c) c)
                    ((not (eqv? c #\x1e)) (find (read)))
                    (else
                     (let ((out (open-output-string))
                           (limit (limit-of
                                   (json-number-of-character-limit))))
                       (let gather ((c (read)) (count 0))
                         (cond ((or (eof-object? c) (eqv? c #\x1e))
                                (set! separated (char? c))
                                (let ((value (record-value
                                              (get-output-string out))))
                                  (if (eq? value skip) (record) value)))
                               ((and limit (>= count limit))
                                (%json-fail "json: too many characters"))
                               (else
                                (write-char c out)
                                (gather (read) (+ count 1)))))))))))))

    (define (valid-number? x)
      (and (real? x)
           (or (exact-integer? x) (and (inexact? x) (finite? x)))))

    ;; The first part of obj that JSON cannot hold, or #f.
    (define (invalid-part obj)
      (let loop ((work (list obj)))
        (if (null? work)
            #f
            (let ((x (car work)) (rest (cdr work)))
              (cond ((or (eq? x 'null) (boolean? x) (string? x)) (loop rest))
                    ((number? x) (if (valid-number? x) (loop rest) x))
                    ((vector? x) (loop (append (vector->list x) rest)))
                    ((and (list? x)
                          (let keys ((l x))
                            (or (null? l)
                                (and (pair? (car l)) (symbol? (caar l))
                                     (keys (cdr l))))))
                     (loop (append (map cdr x) rest)))
                    (else x))))))

    (define (json-accumulator target)
      (let ((emit (cond ((output-port? target)
                         (lambda (s) (write-string s target)))
                        ((procedure? target) target)
                        (else (%json-fail
                               "json: not a port or accumulator" target))))
            ;; Each structure open as (object? . tokens in it), the
            ;; innermost first.
            (open '())
            (done #f))
        (define (write-json-string s)
          (if (output-port? target)
              (%json-write-string s target)
              (let ((out (open-output-string)))
                (%json-write-string s out)
                (emit (get-output-string out)))))
        (define (separate key?)
          (when (pair? open)
            (let* ((frame (car open)) (n (cdr frame)))
              (cond ((and (car frame) (odd? n)) (emit ":"))
                    ((> n 0) (emit ",")))
              (when (and (car frame) (even? n) (not key?))
                (%json-fail "json: an object key must be a string"))
              (set-cdr! frame (+ n 1)))))
        (define (close object?)
          (unless (and (pair? open) (eq? (caar open) object?)
                       (or (not object?) (even? (cdar open))))
            (%json-fail "json: an end that matches no start"))
          (emit (if object? "}" "]"))
          (set! open (cdr open))
          (when (null? open) (set! done #t)))
        (lambda (token)
          (when done
            (%json-fail "json: a token after the end of the text" token))
          (cond ((eq? token 'array-start)
                 (separate #f) (emit "[") (set! open (cons (cons #f 0) open)))
                ((eq? token 'object-start)
                 (separate #f) (emit "{") (set! open (cons (cons #t 0) open)))
                ((eq? token 'array-end) (close #f))
                ((eq? token 'object-end) (close #t))
                ((string? token) (separate #t) (write-json-string token))
                ((or (eq? token 'null) (boolean? token)
                     (and (number? token) (valid-number? token)))
                 (separate #f)
                 (emit (cond ((eq? token 'null) "null")
                             ((eq? token #t) "true")
                             ((eq? token #f) "false")
                             (else (number->string token)))))
                (else (%json-fail "json: not a token" token)))
          (when (null? open) (set! done #t)))))

    ;; The tokens of the entries of an alist, followed by more.
    (define (entry-tokens alist more)
      (let loop ((l (reverse alist)) (tokens more))
        (if (null? l)
            tokens
            (loop (cdr l)
                  (cons (symbol->string (caar l)) (cons (cdar l) tokens))))))

    (define (json-write obj . args)
      (let ((bad (invalid-part obj)))
        (when bad (%json-fail "json: not a JSON value" bad)))
      (let ((put (json-accumulator
                  (if (null? args) (current-output-port) (car args)))))
        (let loop ((work (list obj)))
          (unless (null? work)
            (let ((x (car work)) (rest (cdr work)))
              (cond ((memq x '(array-end object-end))
                     (put x) (loop rest))
                    ((vector? x)
                     (put 'array-start)
                     (loop (append (vector->list x) (cons 'array-end rest))))
                    ((list? x)
                     (put 'object-start)
                     (loop (entry-tokens x (cons 'object-end rest))))
                    (else (put x) (loop rest))))))))))

;; The same under a name that says what it is.
(define-library (json)
  (import (srfi 180))
  (export json-null? json-error? json-error-reason json-nesting-depth-limit
          json-number-of-character-limit json-generator json-fold json-read
          json-lines-read json-sequence-read json-accumulator json-write))
