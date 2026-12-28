;;; Standard procedures that call procedures, and the standard macros.
;;; Names starting with % are internal.

(define (call-with-values producer consumer)
  (%apply-values consumer (producer)))

;; Calls proc for a native procedure of a module, which then resumes in k
;; with state and the values proc returned.

(define (%call-native proc args k state)
  (%apply-values (lambda vals (apply k state vals)) (apply proc args)))

;; The winders are a list of (before . after) pairs, innermost first. Only
;; those of parameterize have the same procedure as before and after.

(define (dynamic-wind before thunk after)
  (%wind before thunk (if (eq? before after) (lambda () (after)) after)))

;; Restores the parameters of an evaluation that ended early, given its
;; winders, and runs nothing else of them.
(define (%abandon-winders winders)
  (if (pair? winders)
      (begin
        (if (eq? (caar winders) (cdar winders))
            ((cdar winders)))
        (%abandon-winders (cdr winders)))))

(define (%wind before thunk after)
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
    (%wind swap! thunk swap!)))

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

;; The program's end.

(define (exit . obj)
  (%unwind-to '())
  (%exit (if (null? obj) #t (car obj))))

(define (emergency-exit . obj)
  (%exit (if (null? obj) #t (car obj))))

;; Loading files and evaluating in environments.

(define (load name . env)
  (let ((env (if (null? env) (interaction-environment) (car env))))
    (call-with-input-file name
      (lambda (port)
        (let loop ()
          (let ((thunk (%compile-next port env name)))
            (unless (eof-object? thunk)
              (thunk)
              (loop))))))))

(define (environment . sets)
  (let ((env (%make-environment)))
    (unless (null? sets)
      (eval (cons 'import sets) env))
    env))

(define (scheme-report-environment version)
  (if (eqv? version 5)
      (environment '(scheme r5rs))
      (error "scheme-report-environment: unsupported version" version)))

(define (null-environment version)
  (if (eqv? version 5)
      (environment '(only (scheme r5rs) quote quasiquote lambda if set!
                          cond case and or let let* letrec begin do delay
                          define define-syntax let-syntax letrec-syntax
                          syntax-rules else => ...))
      (error "null-environment: unsupported version" version)))

;; The standard libraries, as records #(name environment exports loaded?)
;; that the compiler knows; an environment of #f is this one.

(define %libraries
  (map (lambda (library) (vector (car library) #f (cdr library) #t))
       '(((scheme base)
          * + - ... / < <= = => > >= _ abs and append apply assoc assq
          assv begin binary-port? boolean=? boolean? bytevector
          bytevector-append bytevector-copy bytevector-copy!
          bytevector-length bytevector-u8-ref bytevector-u8-set!
          bytevector? caar cadr call-with-current-continuation
          call-with-port call-with-values call/cc car case cdar cddr cdr
          ceiling char->integer char-ready? char<=? char<? char=? char>=?
          char>? char? close-input-port close-output-port close-port
          complex? cond cond-expand cons current-error-port
          current-input-port current-output-port define
          define-record-type define-syntax define-values denominator do
          dynamic-wind else eof-object eof-object? eq? equal? eqv? error
          error-object-irritants error-object-message error-object? even?
          exact exact-integer-sqrt exact-integer? exact? expt features
          file-error? floor floor-quotient floor-remainder floor/
          flush-output-port for-each gcd get-output-bytevector
          get-output-string guard if include include-ci inexact inexact?
          input-port-open? input-port? integer->char integer? lambda lcm
          length let let* let*-values let-syntax let-values letrec letrec*
          letrec-syntax list list->string list->vector list-copy list-ref
          list-set! list-tail list? make-bytevector make-list
          make-parameter make-string make-vector map max member memq memv
          min modulo negative? newline not null? number->string number?
          numerator odd? open-input-bytevector open-input-string
          open-output-bytevector open-output-string or output-port-open?
          output-port? pair? parameterize peek-char peek-u8 port?
          positive? procedure? quasiquote quote quotient raise
          raise-continuable rational? rationalize read-bytevector
          read-bytevector! read-char read-error? read-line read-string
          read-u8 real? remainder reverse round set! set-car! set-cdr!
          square string string->list string->number string->symbol
          string->utf8 string->vector string-append string-copy
          string-copy! string-fill! string-for-each string-length
          string-map string-ref string-set! string<=? string<? string=?
          string>=? string>? string? substring symbol->string symbol=?
          symbol? syntax-error syntax-rules textual-port? truncate
          truncate-quotient truncate-remainder truncate/ u8-ready? unless
          unquote unquote-splicing utf8->string values vector vector->list
          vector->string vector-append vector-copy vector-copy!
          vector-fill! vector-for-each vector-length vector-map vector-ref
          vector-set! vector? when with-exception-handler write-bytevector
          write-char write-string write-u8 zero?)
         ((scheme case-lambda) case-lambda)
         ((scheme char)
          char-alphabetic? char-ci<=? char-ci<? char-ci=? char-ci>=?
          char-ci>? char-downcase char-foldcase char-lower-case?
          char-numeric? char-upcase char-upper-case? char-whitespace?
          digit-value string-ci<=? string-ci<? string-ci=? string-ci>=?
          string-ci>? string-downcase string-foldcase string-upcase)
         ((scheme complex)
          angle imag-part magnitude make-polar make-rectangular real-part)
         ((scheme cxr)
          caaaar caaadr caaar caadar caaddr caadr cadaar cadadr cadar
          caddar cadddr caddr cdaaar cdaadr cdaar cdadar cdaddr cdadr
          cddaar cddadr cddar cdddar cddddr cdddr)
         ((scheme eval) environment eval)
         ((scheme file)
          call-with-input-file call-with-output-file delete-file
          file-exists? open-binary-input-file open-binary-output-file
          open-input-file open-output-file with-input-from-file
          with-output-to-file)
         ((scheme inexact) acos asin atan cos exp finite? infinite? log nan?
          sin sqrt tan)
         ((scheme lazy) delay delay-force force make-promise promise?)
         ((scheme load) load)
         ((scheme process-context)
          command-line emergency-exit exit get-environment-variable
          get-environment-variables)
         ((scheme read) read)
         ((scheme repl) interaction-environment)
         ((scheme time) current-jiffy current-second jiffies-per-second)
         ((scheme write) display write write-shared write-simple)
         ((scheme r5rs)
          * + - ... / < <= = => > >= abs acos and angle append apply asin
          assoc assq assv atan begin boolean? caaaar caaadr caaar caadar
          caaddr caadr caar cadaar cadadr cadar caddar cadddr caddr cadr
          call-with-current-continuation call-with-input-file
          call-with-output-file call-with-values car case cdaaar cdaadr
          cdaar cdadar cdaddr cdadr cdar cddaar cddadr cddar cdddar cddddr
          cdddr cddr cdr ceiling char->integer char-alphabetic? char-ci<=?
          char-ci<? char-ci=? char-ci>=? char-ci>? char-downcase
          char-lower-case? char-numeric? char-ready? char-upcase
          char-upper-case? char-whitespace? char<=? char<? char=? char>=?
          char>? char? close-input-port close-output-port complex? cond
          cons cos current-input-port current-output-port define
          define-syntax delay denominator display do dynamic-wind else
          eof-object? eq? equal? eqv? eval even? exact->inexact exact? exp
          expt floor for-each force gcd if imag-part inexact->exact
          inexact? input-port? integer->char integer?
          interaction-environment lambda lcm length let let* let-syntax
          letrec letrec-syntax list list->string list->vector list-ref
          list-tail list? load log magnitude make-polar make-rectangular
          make-string make-vector map max member memq memv min modulo
          negative? newline not null-environment null? number->string
          number? numerator odd? open-input-file open-output-file or
          output-port? pair? peek-char positive? procedure? quasiquote
          quote quotient rational? rationalize read read-char real-part
          real? remainder reverse round scheme-report-environment set!
          set-car! set-cdr! sin sqrt string string->list string->number
          string->symbol string-append string-ci<=? string-ci<? string-ci=?
          string-ci>=? string-ci>? string-copy string-fill! string-length
          string-ref string-set! string<=? string<? string=? string>=?
          string>? string? substring symbol->string symbol? syntax-rules
          tan truncate values vector vector->list vector-fill!
          vector-length vector-ref vector-set! vector? with-input-from-file
          with-output-to-file write write-char zero?))))
