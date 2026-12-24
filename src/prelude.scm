;;; Standard procedures that call procedures, written with the core forms.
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
              current-input-port thunk))

(define (with-output-to-file name thunk)
  (%with-port (open-output-file name) %set-current-output-port!
              current-output-port thunk))
