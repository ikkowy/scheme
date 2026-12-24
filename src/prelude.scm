;;; Standard procedures that call procedures, and the standard macros.
;;; Names starting with % are internal.

(define (call-with-values producer consumer)
  (%apply-values consumer (producer)))

;; The winders are a list of (before . after) pairs, innermost first.

(define (dynamic-wind before thunk after)
  (before)
  ((lambda (outer)
     (%set-winders! (cons (cons before after) outer))
     ((lambda (result)
        (%set-winders! outer)
        (after)
        result)
      (thunk)))
   (%winders)))

(define (%common-tail x y)
  ((lambda (lx ly)
     (%common-tail-loop (if (> lx ly) (list-tail x (- lx ly)) x)
                        (if (> ly lx) (list-tail y (- ly lx)) y)))
   (length x)
   (length y)))

(define (%common-tail-loop x y)
  (if (eq? x y)
      x
      (%common-tail-loop (cdr x) (cdr y))))

(define (%unwind-to tail)
  (if (eq? (%winders) tail)
      #f
      ((lambda (winders)
         (%set-winders! (cdr winders))
         ((cdar winders))
         (%unwind-to tail))
       (%winders))))

(define (%wind-to to tail)
  (if (eq? to tail)
      #f
      (begin
        (%wind-to (cdr to) tail)
        ((caar to))
        (%set-winders! to))))

(define (%rewind to)
  ((lambda (tail)
     (%unwind-to tail)
     (%wind-to to tail))
   (%common-tail (%winders) to)))

;; Calling a continuation object comes here.
(define (%invoke-continuation k . vals)
  (%rewind (%continuation-winders k))
  (%resume k (apply values vals)))

;; The handlers are a list of procedures, innermost first.

(define (%with-handlers handlers thunk)
  ((lambda (saved)
     (dynamic-wind
       (lambda () (%set-handlers! handlers))
       thunk
       (lambda () (%set-handlers! saved))))
   (%handlers)))

(define (with-exception-handler handler thunk)
  (if (procedure? handler)
      #f
      (error "with-exception-handler: handler is not a procedure" handler))
  (%with-handlers (cons handler (%handlers)) thunk))

(define (raise-continuable obj)
  ((lambda (handlers)
     (if (null? handlers)
         (%uncaught obj)
         (%with-handlers (cdr handlers)
                         (lambda () ((car handlers) obj)))))
   (%handlers)))

(define (raise obj)
  ((lambda (handlers)
     (if (null? handlers)
         (%uncaught obj)
         (begin
           (%with-handlers (cdr handlers)
                           (lambda () ((car handlers) obj)))
           (%with-handlers
             (cdr handlers)
             (lambda ()
               (error "handler returned from non-continuable exception"
                      obj))))))
   (%handlers)))

;; Mapping over lists, vectors and strings.

(define (%map1 f l acc)
  (if (pair? l)
      (%map1 f (cdr l) (cons (f (car l)) acc))
      (reverse acc)))

(define (%all-pairs? ls)
  (if (null? ls)
      #t
      (if (pair? (car ls)) (%all-pairs? (cdr ls)) #f)))

(define (%cars ls)
  (if (null? ls) '() (cons (caar ls) (%cars (cdr ls)))))

(define (%cdrs ls)
  (if (null? ls) '() (cons (cdar ls) (%cdrs (cdr ls)))))

(define (%map-n f ls acc)
  (if (%all-pairs? ls)
      (%map-n f (%cdrs ls) (cons (apply f (%cars ls)) acc))
      (reverse acc)))

(define (map f l . ls)
  (if (null? ls)
      (%map1 f l '())
      (%map-n f (cons l ls) '())))

(define (%for-each1 f l)
  (if (pair? l)
      (begin (f (car l)) (%for-each1 f (cdr l)))
      (if #f #f)))

(define (%for-each-n f ls)
  (if (%all-pairs? ls)
      (begin (apply f (%cars ls)) (%for-each-n f (%cdrs ls)))
      (if #f #f)))

(define (for-each f l . ls)
  (if (null? ls)
      (%for-each1 f l)
      (%for-each-n f (cons l ls))))

(define (vector-map f v . vs)
  (list->vector
    (apply map f (vector->list v) (map vector->list vs))))

(define (vector-for-each f v . vs)
  (apply for-each f (vector->list v) (map vector->list vs)))

(define (string-map f s . ss)
  (list->string
    (apply map f (string->list s) (map string->list ss))))

(define (string-for-each f s . ss)
  (apply for-each f (string->list s) (map string->list ss)))

;; Searching with a comparison of choice.

(define (%member x l same?)
  (if (pair? l)
      (if (same? x (car l)) l (%member x (cdr l) same?))
      #f))

(define (member x l . compare)
  (%member x l (if (null? compare) equal? (car compare))))

(define (%assoc x l same?)
  (if (pair? l)
      (if (same? x (caar l)) (car l) (%assoc x (cdr l) same?))
      #f))

(define (assoc x l . compare)
  (%assoc x l (if (null? compare) equal? (car compare))))

;; Ports.

(define (call-with-port port proc)
  ((lambda (result)
     (close-port port)
     result)
   (proc port)))

(define (call-with-input-file name proc)
  (call-with-port (open-input-file name) proc))

(define (call-with-output-file name proc)
  (call-with-port (open-output-file name) proc))

(define (%with-port port install current thunk)
  ((lambda (saved)
     (dynamic-wind
       (lambda () (install port))
       (lambda ()
         ((lambda (result)
            (close-port port)
            result)
          (thunk)))
       (lambda () (install saved))))
   (current)))

(define (with-input-from-file name thunk)
  (%with-port (open-input-file name) %set-current-input-port!
              %current-input-port thunk))

(define (with-output-to-file name thunk)
  (%with-port (open-output-file name) %set-current-output-port!
              %current-output-port thunk))
;; Parameters. A parameter called with the key gives its converter and
;; a procedure that sets its value.

(define %parameter-key (list 'parameter))

(define (%make-parameter get set convert)
  (lambda args
    (cond ((null? args) (get))
          ((eq? (car args) %parameter-key) (cons convert set))
          (else (error "parameter: expected 0 arguments, got" args)))))

(define (make-parameter value . converter)
  (let* ((convert (if (null? converter) (lambda (x) x) (car converter)))
         (value (convert value)))
    (%make-parameter (lambda () value)
                     (lambda (new) (set! value new))
                     convert)))

(define current-input-port
  (%make-parameter %current-input-port %set-current-input-port!
                   (lambda (x) x)))

(define current-output-port
  (%make-parameter %current-output-port %set-current-output-port!
                   (lambda (x) x)))

(define current-error-port
  (%make-parameter %current-error-port %set-current-error-port!
                   (lambda (x) x)))

(define (%parameterize params values thunk)
  (let* ((access (map (lambda (p) (p %parameter-key)) params))
         (inner (map (lambda (a v) ((car a) v)) access values)))
    (define (swap!)
      (let ((outer (map (lambda (p) (p)) params)))
        (for-each (lambda (a v) ((cdr a) v)) access inner)
        (set! inner outer)))
    (dynamic-wind swap! thunk swap!)))

(define-syntax parameterize
  (syntax-rules ()
    ((_ () body ...) (let () body ...))
    ((_ ((param value) ...) body ...)
     (%parameterize (list param ...) (list value ...)
                    (lambda () body ...)))))

;; Multiple values.

(define-syntax let-values
  (syntax-rules ()
    ((_ (binding ...) body0 body1 ...)
     (let-values "bind" (binding ...) () (let () body0 body1 ...)))
    ((_ "bind" () tmps body)
     (let tmps body))
    ((_ "bind" ((b0 e0) binding ...) tmps body)
     (let-values "mktmp" b0 e0 () (binding ...) tmps body))
    ((_ "mktmp" () e0 args bindings tmps body)
     (call-with-values
       (lambda () e0)
       (lambda args (let-values "bind" bindings tmps body))))
    ((_ "mktmp" (a . b) e0 (arg ...) bindings (tmp ...) body)
     (let-values "mktmp" b e0 (arg ... x) bindings (tmp ... (a x)) body))
    ((_ "mktmp" a e0 (arg ...) bindings (tmp ...) body)
     (call-with-values
       (lambda () e0)
       (lambda (arg ... . x)
         (let-values "bind" bindings (tmp ... (a x)) body))))))

(define-syntax let*-values
  (syntax-rules ()
    ((_ () body0 body1 ...) (let () body0 body1 ...))
    ((_ (binding0 binding1 ...) body0 body1 ...)
     (let-values (binding0) (let*-values (binding1 ...) body0 body1 ...)))))

(define-syntax define-values
  (syntax-rules ()
    ((_ () expr)
     (define dummy (call-with-values (lambda () expr) (lambda args #f))))
    ((_ (var) expr)
     (define var expr))
    ((_ (var0 var1 ... varn) expr)
     (begin
       (define var0 (call-with-values (lambda () expr) list))
       (define var1 (let ((v (cadr var0))) (set-cdr! var0 (cddr var0)) v))
       ...
       (define varn (let ((v (cadr var0))) (set! var0 (car var0)) v))))
    ((_ (var0 var1 ... . varn) expr)
     (begin
       (define var0 (call-with-values (lambda () expr) list))
       (define var1 (let ((v (cadr var0))) (set-cdr! var0 (cddr var0)) v))
       ...
       (define varn (let ((v (cdr var0))) (set! var0 (car var0)) v))))
    ((_ var expr)
     (define var (call-with-values (lambda () expr) list)))))

(define (%case-lambda procs)
  (lambda args
    (let ((n (length args)))
      (let loop ((ps procs))
        (cond ((null? ps) (error "case-lambda: no clause takes" n))
              ((%arity-accepts? (car ps) n) (apply (car ps) args))
              (else (loop (cdr ps))))))))

(define-syntax case-lambda
  (syntax-rules ()
    ((_ (formals body0 body1 ...) ...)
     (%case-lambda (list (lambda formals body0 body1 ...) ...)))))

;; Exceptions.

(define-syntax %guard-aux
  (syntax-rules (else =>)
    ((_ reraise (else result1 result2 ...))
     (begin result1 result2 ...))
    ((_ reraise (test => result))
     (let ((temp test))
       (if temp (result temp) reraise)))
    ((_ reraise (test => result) clause1 clause2 ...)
     (let ((temp test))
       (if temp (result temp) (%guard-aux reraise clause1 clause2 ...))))
    ((_ reraise (test))
     (or test reraise))
    ((_ reraise (test) clause1 clause2 ...)
     (let ((temp test))
       (if temp temp (%guard-aux reraise clause1 clause2 ...))))
    ((_ reraise (test result1 result2 ...))
     (if test (begin result1 result2 ...) reraise))
    ((_ reraise (test result1 result2 ...) clause1 clause2 ...)
     (if test
         (begin result1 result2 ...)
         (%guard-aux reraise clause1 clause2 ...)))))

(define-syntax guard
  (syntax-rules ()
    ((_ (var clause ...) e1 e2 ...)
     ((call/cc
        (lambda (guard-k)
          (with-exception-handler
            (lambda (condition)
              ((call/cc
                 (lambda (handler-k)
                   (guard-k
                     (lambda ()
                       (let ((var condition))
                         (%guard-aux
                           (handler-k
                             (lambda () (raise-continuable condition)))
                           clause ...))))))))
            (lambda ()
              (call-with-values
                (lambda () e1 e2 ...)
                (lambda args
                  (guard-k (lambda () (apply values args)))))))))))))

;; Records.

(define (%record-constructor type fields name)
  (let ((indices (map (lambda (f) (%record-field-index type f)) fields))
        (n (length fields)))
    (lambda args
      (if (= (length args) n)
          (let ((record (%make-record type)))
            (for-each (lambda (i x) (%record-set! record i x)) indices args)
            record)
          (error (string-append (symbol->string name)
                                ": wrong number of arguments")
                 args)))))

(define (%record-predicate type)
  (lambda (obj) (%record? obj type)))

(define (%record-accessor type field name)
  (let ((i (%record-field-index type field)))
    (lambda (record)
      (if (%record? record type)
          (%record-ref record i)
          (error (string-append (symbol->string name)
                                ": wrong type of argument")
                 record)))))

(define (%record-modifier type field name)
  (let ((i (%record-field-index type field)))
    (lambda (record value)
      (if (%record? record type)
          (%record-set! record i value)
          (error (string-append (symbol->string name)
                                ": wrong type of argument")
                 record)))))

(define-syntax %define-record-field
  (syntax-rules ()
    ((_ type field)
     (begin))
    ((_ type field accessor)
     (define accessor (%record-accessor type 'field 'accessor)))
    ((_ type field accessor modifier)
     (begin
       (define accessor (%record-accessor type 'field 'accessor))
       (define modifier (%record-modifier type 'field 'modifier))))))

(define-syntax define-record-type
  (syntax-rules ()
    ((_ type #f predicate (field . procedures) ...)
     (begin
       (define type (%make-record-type 'type '(field ...)))
       (define predicate (%record-predicate type))
       (%define-record-field type field . procedures)
       ...))
    ((_ type (constructor argument ...) predicate (field . procedures) ...)
     (begin
       (define type (%make-record-type 'type '(field ...)))
       (define constructor
         (%record-constructor type '(argument ...) 'constructor))
       (define predicate (%record-predicate type))
       (%define-record-field type field . procedures)
       ...))))

;; Promises. A promise holds a pair (done? . value) that promises made by
;; delay-force share once one forces the other.

(define %promise-type (%make-record-type 'promise '(state)))

(define (%make-promise done? value)
  (let ((promise (%make-record %promise-type)))
    (%record-set! promise 0 (cons done? value))
    promise))

(define (promise? obj)
  (%record? obj %promise-type))

(define (make-promise obj)
  (if (promise? obj) obj (%make-promise #t obj)))

(define-syntax delay-force
  (syntax-rules ()
    ((_ expression) (%make-promise #f (lambda () expression)))))

(define-syntax delay
  (syntax-rules ()
    ((_ expression) (delay-force (%make-promise #t expression)))))

(define (force promise)
  (if (promise? promise)
      (let loop ()
        (let ((state (%record-ref promise 0)))
          (if (car state)
              (cdr state)
              (let* ((next ((cdr state)))
                     (state (%record-ref promise 0)))
                (unless (car state)
                  (let ((next-state (%record-ref next 0)))
                    (set-car! state (car next-state))
                    (set-cdr! state (cdr next-state))
                    (%record-set! next 0 state)))
                (loop)))))
      promise))

;; Features.

(define (features)
  (list 'r7rs 'exact-closed 'exact-complex 'ieee-float 'full-unicode
        'ratios))

(define-syntax cond-expand
  (syntax-rules (and or not else library scheme r7rs exact-closed
                 exact-complex ieee-float full-unicode ratios)
    ((_) (begin))
    ((_ (else body ...)) (begin body ...))
    ((_ ((and) body ...) more ...) (begin body ...))
    ((_ ((and req1 req2 ...) body ...) more ...)
     (cond-expand
       (req1 (cond-expand ((and req2 ...) body ...) more ...))
       more ...))
    ((_ ((or) body ...) more ...) (cond-expand more ...))
    ((_ ((or req1 req2 ...) body ...) more ...)
     (cond-expand
       (req1 (begin body ...))
       (else (cond-expand ((or req2 ...) body ...) more ...))))
    ((_ ((not req) body ...) more ...)
     (cond-expand
       (req (cond-expand more ...))
       (else body ...)))
    ((_ ((library (scheme . name)) body ...) more ...) (begin body ...))
    ((_ ((library name) body ...) more ...) (cond-expand more ...))
    ((_ (r7rs body ...) more ...) (begin body ...))
    ((_ (exact-closed body ...) more ...) (begin body ...))
    ((_ (exact-complex body ...) more ...) (begin body ...))
    ((_ (ieee-float body ...) more ...) (begin body ...))
    ((_ (full-unicode body ...) more ...) (begin body ...))
    ((_ (ratios body ...) more ...) (begin body ...))
    ((_ (feature body ...) more ...) (cond-expand more ...))))
