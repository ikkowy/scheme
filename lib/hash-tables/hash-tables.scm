;; Comparators as SRFI 128 describes them, hash tables as SRFI 125 does,
;; and SRFI 69 on them, on the natives of hash-tables.c, which hash. Nothing
;; here recurses on the depth of a value.

(define-library (srfi 128)
  (import (scheme base) (scheme char) (scheme complex) (scheme inexact)
          (native))
  (export comparator? comparator-ordered? comparator-hashable?
          make-comparator make-pair-comparator make-list-comparator
          make-vector-comparator make-eq-comparator make-eqv-comparator
          make-equal-comparator boolean-hash char-hash char-ci-hash
          string-hash string-ci-hash symbol-hash number-hash
          make-default-comparator default-hash comparator-register-default!
          comparator-type-test-predicate comparator-equality-predicate
          comparator-ordering-predicate comparator-hash-function
          comparator-test-type comparator-check-type comparator-hash
          hash-bound hash-salt =? <? >? <=? >=? comparator-if<=>)
  (begin
    (define-record-type <comparator>
      (%make-comparator type-test equality ordering hash ordered? hashable?)
      comparator?
      (type-test comparator-type-test-predicate)
      (equality comparator-equality-predicate)
      (ordering comparator-ordering-predicate)
      (hash comparator-hash-function)
      (ordered? comparator-ordered?)
      (hashable? comparator-hashable?))

    (define (make-comparator type-test equality ordering hash)
      (%make-comparator
       (if (eq? type-test #t) (lambda (x) #t) type-test)
       (if (eq? equality #t)
           (lambda (x y) (and (not (ordering x y)) (not (ordering y x))))
           equality)
       (or ordering (lambda (x y) (error "comparator: no ordering" x y)))
       (or hash (lambda (x . bound) (error "comparator: no hash" x)))
       (if ordering #t #f)
       (if hash #t #f)))

    ;; Hashes take a second argument, as SRFI 69 passes one, and ignore it.
    (define (boolean-hash obj . bound) (%equal-hash obj))
    (define (char-hash obj . bound) (%equal-hash obj))
    (define (char-ci-hash obj . bound) (%equal-hash (char-foldcase obj)))
    (define (string-hash obj . bound) (%string-hash obj #f))
    (define (string-ci-hash obj . bound) (%string-hash obj #t))
    (define (symbol-hash obj . bound) (%equal-hash obj))

    ;; A number with the hash of all numbers = to it.
    (define (number-key x)
      (cond ((not (real? x))
             (cons (number-key (real-part x)) (number-key (imag-part x))))
            ((or (exact? x) (not (finite? x))) x)
            (else (exact x))))

    (define (number-hash obj . bound) (%equal-hash (number-key obj)))

    (define (default-hash obj . bound)
      (if (number? obj) (number-hash obj) (%equal-hash obj)))

    (define-syntax hash-bound
      (syntax-rules () ((_) 1152921504606846976)))

    (define salt (%string-hash "salt" #f))

    (define-syntax hash-salt
      (syntax-rules () ((_) salt)))

    (define (comparator-test-type comparator obj)
      ((comparator-type-test-predicate comparator) obj))

    (define (comparator-check-type comparator obj)
      (or (comparator-test-type comparator obj)
          (error "comparator-check-type: not of the type" obj)))

    (define (comparator-hash comparator obj)
      ((comparator-hash-function comparator) obj))

    (define (=? comparator a b . more)
      (let ((same? (comparator-equality-predicate comparator)))
        (let loop ((a a) (b b) (more more))
          (and (same? a b)
               (or (null? more) (loop b (car more) (cdr more)))))))

    (define (chain-ordered less? a b more)
      (let loop ((a a) (b b) (more more))
        (and (less? a b)
             (or (null? more) (loop b (car more) (cdr more))))))

    (define (<? comparator a b . more)
      (chain-ordered (comparator-ordering-predicate comparator) a b more))

    (define (>? comparator a b . more)
      (let ((less? (comparator-ordering-predicate comparator)))
        (chain-ordered (lambda (x y) (less? y x)) a b more)))

    (define (<=? comparator a b . more)
      (let ((less? (comparator-ordering-predicate comparator)))
        (chain-ordered (lambda (x y) (not (less? y x))) a b more)))

    (define (>=? comparator a b . more)
      (let ((less? (comparator-ordering-predicate comparator)))
        (chain-ordered (lambda (x y) (not (less? x y))) a b more)))

    (define-syntax comparator-if<=>
      (syntax-rules ()
        ((_ a b less equal greater)
         (comparator-if<=> (make-default-comparator) a b less equal greater))
        ((_ comparator a b less equal greater)
         (let ((c comparator) (x a) (y b))
           (cond ((<? c x y) less)
                 ((=? c x y) equal)
                 (else greater))))))

    (define (combine h part)
      (modulo (+ (* h 31) part) 1152921504606846976))

    (define (make-pair-comparator car-comparator cdr-comparator)
      (make-comparator
       (lambda (x)
         (and (pair? x)
              (comparator-test-type car-comparator (car x))
              (comparator-test-type cdr-comparator (cdr x))))
       (lambda (x y)
         (and (=? car-comparator (car x) (car y))
              (=? cdr-comparator (cdr x) (cdr y))))
       (lambda (x y)
         (cond ((not (=? car-comparator (car x) (car y)))
                (<? car-comparator (car x) (car y)))
               (else (<? cdr-comparator (cdr x) (cdr y)))))
       (lambda (x . bound)
         (combine (comparator-hash car-comparator (car x))
                  (comparator-hash cdr-comparator (cdr x))))))

    (define (make-list-comparator element-comparator type-test empty? head
                                  tail)
      (make-comparator
       (lambda (x)
         (and (type-test x)
              (let loop ((x x))
                (or (empty? x)
                    (and (comparator-test-type element-comparator (head x))
                         (loop (tail x)))))))
       (lambda (x y)
         (let loop ((x x) (y y))
           (cond ((empty? x) (empty? y))
                 ((empty? y) #f)
                 (else (and (=? element-comparator (head x) (head y))
                            (loop (tail x) (tail y)))))))
       (lambda (x y)
         (let loop ((x x) (y y))
           (cond ((empty? x) (not (empty? y)))
                 ((empty? y) #f)
                 ((=? element-comparator (head x) (head y))
                  (loop (tail x) (tail y)))
                 (else (<? element-comparator (head x) (head y))))))
       (lambda (x . bound)
         (let loop ((x x) (h 0))
           (if (empty? x)
               h
               (loop (tail x)
                     (combine h (comparator-hash element-comparator
                                                 (head x)))))))))

    (define (make-vector-comparator element-comparator type-test length ref)
      (make-comparator
       (lambda (x)
         (and (type-test x)
              (let ((n (length x)))
                (let loop ((k 0))
                  (or (= k n)
                      (and (comparator-test-type element-comparator (ref x k))
                           (loop (+ k 1))))))))
       (lambda (x y)
         (let ((n (length x)))
           (and (= n (length y))
                (let loop ((k 0))
                  (or (= k n)
                      (and (=? element-comparator (ref x k) (ref y k))
                           (loop (+ k 1))))))))
       (lambda (x y)
         (let ((n (length x)) (m (length y)))
           (cond ((< n m) #t)
                 ((> n m) #f)
                 (else
                  (let loop ((k 0))
                    (cond ((= k n) #f)
                          ((=? element-comparator (ref x k) (ref y k))
                           (loop (+ k 1)))
                          (else (<? element-comparator (ref x k)
                                    (ref y k)))))))))
       (lambda (x . bound)
         (let ((n (length x)))
           (let loop ((k 0) (h n))
             (if (= k n)
                 h
                 (loop (+ k 1)
                       (combine h (comparator-hash element-comparator
                                                   (ref x k))))))))))

    ;; The comparators registered for the default comparator, in order.
    (define registered '())

    (define (comparator-register-default! comparator)
      (set! registered (append registered (list comparator))))

    ;; Where a value comes in the default order, and the comparator
    ;; registered for it, if any.
    (define (rank x)
      (cond ((null? x) 0)
            ((pair? x) 1)
            ((boolean? x) 2)
            ((char? x) 3)
            ((string? x) 4)
            ((symbol? x) 5)
            ((number? x) 6)
            ((vector? x) 7)
            ((bytevector? x) 8)
            ((null? registered) 1000)
            (else
             (let loop ((l registered) (k 9))
               (cond ((null? l) 1000)
                     ((comparator-test-type (car l) x) k)
                     (else (loop (cdr l) (+ k 1))))))))

    (define (real-compare x y)
      (cond ((< x y) -1)
            ((< y x) 1)
            ((eqv? x y) 0)
            ;; Equal in value but not the same: exact first, -0.0 first.
            ((exact? x) -1)
            ((exact? y) 1)
            ((eqv? x -0.0) -1)
            (else 1)))

    (define (number-compare x y)
      (if (and (real? x) (real? y))
          (real-compare x y)
          (let ((c (real-compare (real-part x) (real-part y))))
            (if (= c 0) (real-compare (imag-part x) (imag-part y)) c))))

    ;; The pairs of the elements of x and y, followed by rest.
    (define (element-pairs x y n ref rest)
      (let loop ((k (- n 1)) (rest rest))
        (if (< k 0)
            rest
            (loop (- k 1) (cons (cons (ref x k) (ref y k)) rest)))))

    ;; -1, 0 or 1 as x comes before y, with y or after it in the default
    ;; order; none if they are not equal yet in no order.
    (define (default-compare x y)
      (let loop ((work (list (cons x y))))
        (if (null? work)
            0
            (let* ((x (caar work)) (y (cdar work)) (rest (cdr work))
                   (rx (rank x)) (ry (rank y)))
              (define (by less? same?)
                (cond ((less? x y) -1)
                      ((less? y x) 1)
                      ((same? x y) (loop rest))
                      (else 'none)))
              (cond ((< rx ry) -1)
                    ((> rx ry) 1)
                    ((= rx 0) (loop rest))
                    ((= rx 1)
                     (loop (cons (cons (car x) (car y))
                                 (cons (cons (cdr x) (cdr y)) rest))))
                    ((= rx 2)
                     (cond ((eq? x y) (loop rest)) (x 1) (else -1)))
                    ((= rx 3) (by char<? char=?))
                    ((= rx 4) (by string<? string=?))
                    ((= rx 5)
                     (if (eq? x y)
                         (loop rest)
                         (let ((a (symbol->string x)) (b (symbol->string y)))
                           (if (string<? a b) -1 1))))
                    ((= rx 6)
                     (let ((c (number-compare x y)))
                       (if (= c 0) (loop rest) c)))
                    ((= rx 7)
                     (let ((n (vector-length x)) (m (vector-length y)))
                       (cond ((< n m) -1)
                             ((> n m) 1)
                             (else (loop (element-pairs x y n vector-ref
                                                        rest))))))
                    ((= rx 8)
                     (let ((n (bytevector-length x))
                           (m (bytevector-length y)))
                       (cond ((< n m) -1)
                             ((> n m) 1)
                             (else (loop (element-pairs x y n bytevector-u8-ref
                                                        rest))))))
                    ((= rx 1000) (if (eqv? x y) (loop rest) 'none))
                    (else
                     (let ((c (list-ref registered (- rx 9))))
                       (by (comparator-ordering-predicate c)
                           (comparator-equality-predicate c)))))))))

    (define (default-equality x y)
      (if (null? registered)
          (equal? x y)
          (eqv? (default-compare x y) 0)))

    (define (default-ordering x y)
      (eqv? (default-compare x y) -1))

    (define default-comparator
      (make-comparator #t default-equality default-ordering default-hash))

    (define (make-default-comparator) default-comparator)

    (define eq-comparator
      (make-comparator #t eq? default-ordering default-hash))
    (define eqv-comparator
      (make-comparator #t eqv? default-ordering default-hash))
    (define equal-comparator
      (make-comparator #t equal? default-ordering default-hash))

    (define (make-eq-comparator) eq-comparator)
    (define (make-eqv-comparator) eqv-comparator)
    (define (make-equal-comparator) equal-comparator)))

(define-library (srfi 125)
  (import (scheme base) (scheme char) (srfi 128) (native))
  (export make-hash-table hash-table hash-table-unfold alist->hash-table
          hash-table? hash-table-contains? hash-table-exists?
          hash-table-empty? hash-table=? hash-table-mutable? hash-table-ref
          hash-table-ref/default hash-table-set! hash-table-delete!
          hash-table-intern! hash-table-update! hash-table-update!/default
          hash-table-pop! hash-table-clear! hash-table-size hash-table-keys
          hash-table-values hash-table-entries hash-table-find
          hash-table-count hash-table-map hash-table-for-each hash-table-walk
          hash-table-map! hash-table-map->list hash-table-fold
          hash-table-prune! hash-table-copy hash-table-empty-copy
          hash-table->alist hash-table-union! hash-table-merge!
          hash-table-intersection! hash-table-difference! hash-table-xor!
          hash string-hash string-ci-hash hash-by-identity
          hash-table-equivalence-function hash-table-hash-function)
  (begin
    ;; Entries are vectors of a key, its value and its code: for tables of
    ;; eq? and eqv?, the hash of the key's identity, from old-base up if
    ;; only major collections change it and below 0 if any may; for others,
    ;; the hash. Buckets hold lists of entries, each where its code says.
    ;; Young entries, whose codes are below 0, are also in a list, so that
    ;; after minor collections only they are hashed again; the stamps note
    ;; when the codes were right.
    (define-record-type <hash-table>
      (%make-table kind equivalence hash buckets size mutable? young old
                   newcomers stamp major-stamp)
      hash-table?
      (kind table-kind)
      (equivalence hash-table-equivalence-function)
      (hash hash-table-hash-function)
      (buckets table-buckets set-table-buckets!)
      (size hash-table-size set-table-size!)
      (mutable? hash-table-mutable? set-table-mutable!)
      (young table-young set-table-young!)
      (old table-old set-table-old!)
      (newcomers table-newcomers set-table-newcomers!)
      (stamp table-stamp set-table-stamp!)
      (major-stamp table-major-stamp set-table-major-stamp!))

    (define old-base (expt 2 60))

    (define (hash obj . bound) (default-hash obj))
    (define (hash-by-identity obj . bound) (default-hash obj))

    (define (key-code table key)
      (case (table-kind table)
        ((eq) (%identity-hash key #f))
        ((eqv) (%identity-hash key #t))
        (else ((hash-table-hash-function table) key))))

    (define (index code buckets)
      (modulo (if (< code 0) (- -1 code) code) (vector-length buckets)))

    (define (same-key? table a b)
      (case (table-kind table)
        ((eq) (eq? a b))
        ((eqv) (eqv? a b))
        (else ((hash-table-equivalence-function table) a b))))

    (define (search table key code)
      (let ((buckets (table-buckets table))
            (general? (eq? (table-kind table) 'general)))
        (let loop ((chain (vector-ref buckets (index code buckets))))
          (cond ((null? chain) #f)
                ((let ((e (car chain)))
                   (if general?
                       (and (eqv? (vector-ref e 2) code)
                            (same-key? table (vector-ref e 0) key))
                       (same-key? table (vector-ref e 0) key)))
                 (car chain))
                (else (loop (cdr chain)))))))

    ;; Every entry, looked at one by one, for when codes keep changing.
    (define (scan table key)
      (let ((buckets (table-buckets table)))
        (let loop ((k 0))
          (and (< k (vector-length buckets))
               (let chain ((c (vector-ref buckets k)))
                 (cond ((null? c) (loop (+ k 1)))
                       ((same-key? table (vector-ref (car c) 0) key) (car c))
                       (else (chain (cdr c)))))))))

    ;; The pairs of all buckets in one list, leaving the buckets empty.
    (define (gather! buckets)
      (let loop ((k 0) (all '()))
        (if (= k (vector-length buckets))
            all
            (let chain ((p (vector-ref buckets k)) (all all))
              (if (null? p)
                  (begin (vector-set! buckets k '()) (loop (+ k 1) all))
                  (let ((next (cdr p)))
                    (set-cdr! p all)
                    (chain next p)))))))

    ;; Puts the pairs of entries into the buckets their codes name.
    (define (spread! pairs buckets)
      (let loop ((p pairs))
        (unless (null? p)
          (let ((next (cdr p))
                (k (index (vector-ref (car p) 2) buckets)))
            (set-cdr! p (vector-ref buckets k))
            (vector-set! buckets k p)
            (loop next)))))

    ;; Keeps the young entries of the list, by the codes they have.
    (define (keep-young! table)
      (let loop ((p (table-newcomers table)) (kept '()))
        (if (null? p)
            (set-table-newcomers! table kept)
            (let ((next (cdr p)))
              (when (< (vector-ref (car p) 2) 0)
                (set-cdr! p kept)
                (set! kept p))
              (loop next kept)))))

    ;; Computes all codes again where they are, allocating nothing, so that
    ;; no collection moves keys meanwhile.
    (define (rehash! table)
      (let retry ((tries 0))
        (let* ((moves (%moves))
               (majors (%major-moves))
               (buckets (table-buckets table))
               (pairs (gather! buckets)))
          (let loop ((p pairs) (young 0) (old 0))
            (if (pair? p)
                (let ((code (key-code table (vector-ref (car p) 0))))
                  (vector-set! (car p) 2 code)
                  (loop (cdr p) (if (< code 0) (+ young 1) young)
                        (if (>= code old-base) (+ old 1) old)))
                (begin
                  (spread! pairs buckets)
                  (set-table-young! table young)
                  (set-table-old! table old)
                  (keep-young! table)
                  (cond ((= moves (%moves))
                         (set-table-stamp! table moves)
                         (set-table-major-stamp! table majors))
                        ((< tries 2) (retry (+ tries 1))))))))))

    ;; Moves the pair of a young entry from where its code said to where
    ;; it says now, after computing it again.
    (define (rehash-young! table e)
      (let* ((buckets (table-buckets table))
             (k (index (vector-ref e 2) buckets)))
        (let loop ((prev #f) (p (vector-ref buckets k)))
          (if (eq? (car p) e)
              (let ((code (key-code table (vector-ref e 0))))
                (if prev
                    (set-cdr! prev (cdr p))
                    (vector-set! buckets k (cdr p)))
                (vector-set! e 2 code)
                (let ((k (index code buckets)))
                  (set-cdr! p (vector-ref buckets k))
                  (vector-set! buckets k p))
                (unless (< code 0)
                  (set-table-young! table (- (table-young table) 1))
                  (when (>= code old-base)
                    (set-table-old! table (+ (table-old table) 1)))))
              (loop p (cdr p))))))

    ;; Computes the codes of young entries again, for when only minor
    ;; collections happened, allocating nothing.
    (define (rehash-newcomers! table)
      (let retry ((tries 0))
        (let ((moves (%moves))
              (majors (%major-moves))
              (none-old? (= (table-old table) 0)))
          (let loop ((p (table-newcomers table)))
            (when (pair? p)
              (when (< (vector-ref (car p) 2) 0)
                (rehash-young! table (car p)))
              (loop (cdr p))))
          (keep-young! table)
          (cond ((= moves (%moves))
                 (set-table-stamp! table moves)
                 (when none-old? (set-table-major-stamp! table majors)))
                ((< tries 2) (retry (+ tries 1)))))))

    (define (find-entry table key)
      (let retry ((tries 0))
        (let* ((code (key-code table key))
               (moves (%moves))
               (majors (%major-moves))
               (e (search table key code)))
          (cond (e e)
                ((>= tries 3) (scan table key))
                ((and (> (table-old table) 0)
                      (not (= majors (table-major-stamp table))))
                 (rehash! table)
                 (retry (+ tries 1)))
                ((and (> (table-young table) 0)
                      (not (= moves (table-stamp table))))
                 (rehash-newcomers! table)
                 (retry (+ tries 1)))
                (else #f)))))

    (define (grow! table)
      (let* ((old (table-buckets table))
             (new (make-vector (* 2 (vector-length old)) '())))
        (spread! (gather! old) new)
        (set-table-buckets! table new)))

    ;; Adds an entry for a key that has none.
    (define (insert! table key value)
      (let* ((code (key-code table key))
             (identity? (not (eq? (table-kind table) 'general)))
             (young? (and identity? (< code 0)))
             (old? (and identity? (>= code old-base))))
        ;; Stamps from before allocating, which may move the key.
        (when (and young? (= (table-young table) 0))
          (set-table-stamp! table (%moves)))
        (when (and old? (= (table-old table) 0))
          (set-table-major-stamp! table (%major-moves)))
        (let* ((e (vector key value code))
               (buckets (table-buckets table))
               (k (index code buckets)))
          (vector-set! buckets k (cons e (vector-ref buckets k)))
          (set-table-size! table (+ (hash-table-size table) 1))
          (when young?
            (set-table-newcomers! table (cons e (table-newcomers table)))
            (set-table-young! table (+ (table-young table) 1)))
          (when old?
            (set-table-old! table (+ (table-old table) 1)))
          (when (> (hash-table-size table) (* 2 (vector-length buckets)))
            (grow! table)))))

    (define (unlink! table e)
      (let* ((buckets (table-buckets table))
             (k (index (vector-ref e 2) buckets)))
        (let loop ((prev #f) (p (vector-ref buckets k)))
          (cond ((null? p) #f)
                ((eq? (car p) e)
                 (if prev
                     (set-cdr! prev (cdr p))
                     (vector-set! buckets k (cdr p)))
                 (set-table-size! table (- (hash-table-size table) 1))
                 (unless (eq? (table-kind table) 'general)
                   (let ((code (vector-ref e 2)))
                     (cond ((< code 0)
                            ;; Off the list of newcomers when next kept, or
                            ;; now if it was the last.
                            (vector-set! e 2 0)
                            (set-table-young! table (- (table-young table) 1))
                            (when (= (table-young table) 0)
                              (set-table-newcomers! table '())))
                           ((>= code old-base)
                            (set-table-old! table
                                            (- (table-old table) 1)))))))
                (else (loop p (cdr p)))))))

    (define (check-mutable table who)
      (unless (hash-table-mutable? table)
        (error (string-append who ": the hash table is immutable") table)))

    (define (capacity args)
      (let loop ((args args))
        (cond ((null? args) 8)
              ((and (exact-integer? (car args)) (>= (car args) 0))
               (max 8 (min (quotient (car args) 2) 65536)))
              (else (loop (cdr args))))))

    (define (new-table equivalence hash args)
      (let ((kind (cond ((eq? equivalence eq?) 'eq)
                        ((eq? equivalence eqv?) 'eqv)
                        (else 'general)))
            (hash (or hash
                      (cond ((or (eq? equivalence eq?)
                                 (eq? equivalence eqv?))
                             hash-by-identity)
                            ((eq? equivalence equal?) default-hash)
                            ((eq? equivalence string=?) string-hash)
                            ((eq? equivalence string-ci=?) string-ci-hash)
                            (else #f)))))
        (unless (procedure? equivalence)
          (error "make-hash-table: not a comparator or predicate"
                 equivalence))
        (unless hash
          (error "make-hash-table: no hash function for" equivalence))
        (%make-table kind equivalence hash (make-vector (capacity args) '())
                     0 #t 0 0 '() 0 0)))

    (define (make-hash-table first . args)
      (cond ((comparator? first)
             (new-table (comparator-equality-predicate first)
                        (and (comparator-hashable? first)
                             (comparator-hash-function first))
                        args))
            ((and (pair? args) (procedure? (car args)))
             (new-table first (car args) (cdr args)))
            (else (new-table first #f args))))

    (define (like table mutable?)
      (%make-table (table-kind table) (hash-table-equivalence-function table)
                   (hash-table-hash-function table)
                   (make-vector (vector-length (table-buckets table)) '())
                   0 mutable? 0 0 '() 0 0))

    (define (set-one! table key value)
      (let ((e (find-entry table key)))
        (if e
            (vector-set! e 1 value)
            (insert! table key value))))

    (define (hash-table comparator . args)
      (let ((table (make-hash-table comparator)))
        (let loop ((args args))
          (cond ((null? args) (set-table-mutable! table #f) table)
                ((null? (cdr args))
                 (error "hash-table: a key without a value" (car args)))
                ((find-entry table (car args))
                 (error "hash-table: a key given twice" (car args)))
                (else (insert! table (car args) (cadr args))
                      (loop (cddr args)))))))

    (define (hash-table-unfold stop? mapper successor seed comparator . args)
      (let ((table (apply make-hash-table comparator args)))
        (let loop ((seed seed))
          (if (stop? seed)
              table
              (call-with-values (lambda () (mapper seed))
                (lambda (key value)
                  (set-one! table key value)
                  (loop (successor seed))))))))

    (define (alist->hash-table alist first . args)
      (let ((table (apply make-hash-table first args)))
        (for-each (lambda (p)
                    (unless (find-entry table (car p))
                      (insert! table (car p) (cdr p))))
                  alist)
        table))

    (define (hash-table-contains? table key)
      (if (find-entry table key) #t #f))

    (define hash-table-exists? hash-table-contains?)

    (define (hash-table-empty? table) (= (hash-table-size table) 0))

    (define (hash-table-ref table key . args)
      (let ((e (find-entry table key)))
        (cond ((and e (pair? args) (pair? (cdr args)))
               ((cadr args) (vector-ref e 1)))
              (e (vector-ref e 1))
              ((pair? args) ((car args)))
              (else (error "hash-table-ref: no value for the key" key)))))

    (define (hash-table-ref/default table key default)
      (let ((e (find-entry table key)))
        (if e (vector-ref e 1) default)))

    (define (hash-table-set! table . args)
      (check-mutable table "hash-table-set!")
      (let loop ((args args))
        (cond ((null? args) (if #f #f))
              ((null? (cdr args))
               (error "hash-table-set!: a key without a value" (car args)))
              (else (set-one! table (car args) (cadr args))
                    (loop (cddr args))))))

    (define (hash-table-delete! table . keys)
      (check-mutable table "hash-table-delete!")
      (let loop ((keys keys) (count 0))
        (if (null? keys)
            count
            (let ((e (find-entry table (car keys))))
              (when e (unlink! table e))
              (loop (cdr keys) (if e (+ count 1) count))))))

    (define (hash-table-intern! table key failure)
      (check-mutable table "hash-table-intern!")
      (let ((e (find-entry table key)))
        (if e
            (vector-ref e 1)
            (let ((value (failure)))
              (set-one! table key value)
              value))))

    (define (hash-table-update! table key updater . args)
      (check-mutable table "hash-table-update!")
      (set-one! table key (updater (apply hash-table-ref table key args))))

    (define (hash-table-update!/default table key updater default)
      (check-mutable table "hash-table-update!/default")
      (set-one! table key
                (updater (hash-table-ref/default table key default))))

    (define (first-entry table)
      (let ((buckets (table-buckets table)))
        (let loop ((k 0))
          (cond ((= k (vector-length buckets)) #f)
                ((pair? (vector-ref buckets k)) (car (vector-ref buckets k)))
                (else (loop (+ k 1)))))))

    (define (hash-table-pop! table)
      (check-mutable table "hash-table-pop!")
      (let ((e (first-entry table)))
        (unless e (error "hash-table-pop!: the hash table is empty" table))
        (unlink! table e)
        (values (vector-ref e 0) (vector-ref e 1))))

    (define (hash-table-clear! table)
      (check-mutable table "hash-table-clear!")
      (vector-fill! (table-buckets table) '())
      (set-table-size! table 0)
      (set-table-young! table 0)
      (set-table-old! table 0)
      (set-table-newcomers! table '()))

    ;; Folds proc over the entries, the last bucket's first.
    (define (fold-entries proc seed table)
      (let ((buckets (table-buckets table)))
        (let loop ((k 0) (acc seed))
          (if (= k (vector-length buckets))
              acc
              (let chain ((p (vector-ref buckets k)) (acc acc))
                (if (null? p)
                    (loop (+ k 1) acc)
                    (chain (cdr p) (proc (car p) acc))))))))

    (define (hash-table-keys table)
      (fold-entries (lambda (e acc) (cons (vector-ref e 0) acc)) '() table))

    (define (hash-table-values table)
      (fold-entries (lambda (e acc) (cons (vector-ref e 1) acc)) '() table))

    (define (hash-table-entries table)
      (values (hash-table-keys table) (hash-table-values table)))

    (define (hash-table-find proc table failure)
      (let ((buckets (table-buckets table)))
        (let loop ((k 0))
          (if (= k (vector-length buckets))
              (failure)
              (let chain ((p (vector-ref buckets k)))
                (if (null? p)
                    (loop (+ k 1))
                    (or (proc (vector-ref (car p) 0) (vector-ref (car p) 1))
                        (chain (cdr p)))))))))

    (define (hash-table-count pred table)
      (fold-entries (lambda (e n)
                      (if (pred (vector-ref e 0) (vector-ref e 1)) (+ n 1) n))
                    0 table))

    (define (hash-table-map proc comparator table)
      (let ((new (make-hash-table comparator)))
        (fold-entries (lambda (e acc)
                        (set-one! new (vector-ref e 0) (proc (vector-ref e 1))))
                      #f table)
        new))

    (define (hash-table-for-each proc table)
      (fold-entries (lambda (e acc) (proc (vector-ref e 0) (vector-ref e 1)))
                    #f table)
      (if #f #f))

    (define (hash-table-walk table proc) (hash-table-for-each proc table))

    (define (hash-table-map! proc table)
      (check-mutable table "hash-table-map!")
      (fold-entries (lambda (e acc)
                      (vector-set! e 1
                                   (proc (vector-ref e 0) (vector-ref e 1))))
                    #f table)
      (if #f #f))

    (define (hash-table-map->list proc table)
      (fold-entries (lambda (e acc)
                      (cons (proc (vector-ref e 0) (vector-ref e 1)) acc))
                    '() table))

    (define (hash-table-fold a b c)
      (let-values (((proc seed table)
                    (if (hash-table? a) (values b c a) (values a b c))))
        (fold-entries (lambda (e acc)
                        (proc (vector-ref e 0) (vector-ref e 1) acc))
                      seed table)))

    (define (hash-table-prune! proc table)
      (check-mutable table "hash-table-prune!")
      (for-each (lambda (e) (unlink! table e))
                (fold-entries (lambda (e acc)
                                (if (proc (vector-ref e 0) (vector-ref e 1))
                                    (cons e acc)
                                    acc))
                              '() table)))

    (define (hash-table-copy table . mutable?)
      (let ((new (like table #t)))
        (fold-entries (lambda (e acc)
                        (insert! new (vector-ref e 0) (vector-ref e 1)))
                      #f table)
        (set-table-mutable! new (and (pair? mutable?) (car mutable?) #t))
        new))

    (define (hash-table-empty-copy table) (like table #t))

    (define (hash-table->alist table)
      (fold-entries (lambda (e acc)
                      (cons (cons (vector-ref e 0) (vector-ref e 1)) acc))
                    '() table))

    (define (hash-table=? value-comparator a b)
      (and (= (hash-table-size a) (hash-table-size b))
           (call/cc
            (lambda (return)
              (fold-entries
               (lambda (e acc)
                 (let ((other (find-entry b (vector-ref e 0))))
                   (unless (and other
                                (=? value-comparator (vector-ref e 1)
                                    (vector-ref other 1)))
                     (return #f))))
               #f a)
              #t))))

    (define (hash-table-union! a b)
      (check-mutable a "hash-table-union!")
      (fold-entries (lambda (e acc)
                      (unless (find-entry a (vector-ref e 0))
                        (insert! a (vector-ref e 0) (vector-ref e 1))))
                    #f b)
      a)

    (define hash-table-merge! hash-table-union!)

    (define (hash-table-intersection! a b)
      (hash-table-prune! (lambda (key value)
                           (not (hash-table-contains? b key)))
                         a)
      a)

    (define (hash-table-difference! a b)
      (hash-table-prune! (lambda (key value) (hash-table-contains? b key)) a)
      a)

    (define (hash-table-xor! a b)
      (check-mutable a "hash-table-xor!")
      (let ((only-b (fold-entries
                     (lambda (e acc)
                       (if (find-entry a (vector-ref e 0)) acc (cons e acc)))
                     '() b)))
        (hash-table-difference! a b)
        (for-each (lambda (e) (insert! a (vector-ref e 0) (vector-ref e 1)))
                  only-b)
        a))))

(define-library (srfi 69)
  (import (scheme base) (prefix (srfi 125) h:) (prefix (srfi 128) c:))
  (export make-hash-table hash-table? alist->hash-table
          hash-table-equivalence-function hash-table-hash-function
          hash-table-ref hash-table-ref/default hash-table-set!
          hash-table-delete! hash-table-exists? hash-table-update!
          hash-table-update!/default hash-table-size hash-table-keys
          hash-table-values hash-table-walk hash-table-fold hash-table->alist
          hash-table-copy hash-table-merge! hash string-hash string-ci-hash
          hash-by-identity)
  (begin
    (define (make-hash-table . args)
      (apply h:make-hash-table (if (null? args) (list equal?) args)))

    (define (alist->hash-table alist . args)
      (apply h:alist->hash-table alist (if (null? args) (list equal?) args)))

    (define hash-table? h:hash-table?)
    (define hash-table-equivalence-function h:hash-table-equivalence-function)
    (define hash-table-hash-function h:hash-table-hash-function)
    (define hash-table-ref h:hash-table-ref)
    (define hash-table-ref/default h:hash-table-ref/default)
    (define hash-table-set! h:hash-table-set!)
    (define hash-table-delete! h:hash-table-delete!)
    (define hash-table-exists? h:hash-table-contains?)
    (define hash-table-update! h:hash-table-update!)
    (define hash-table-update!/default h:hash-table-update!/default)
    (define hash-table-size h:hash-table-size)
    (define hash-table-keys h:hash-table-keys)
    (define hash-table-values h:hash-table-values)
    (define hash-table-walk h:hash-table-walk)
    (define hash-table->alist h:hash-table->alist)

    (define (hash-table-fold table proc seed)
      (h:hash-table-fold proc seed table))

    (define (hash-table-copy table) (h:hash-table-copy table #t))

    ;; The associations of the second table win.
    (define (hash-table-merge! a b)
      (h:hash-table-for-each
       (lambda (key value) (h:hash-table-set! a key value))
       b)
      a)

    (define (bounded h bound)
      (if (null? bound) h (modulo h (car bound))))

    (define (hash obj . bound) (bounded (c:default-hash obj) bound))
    (define (string-hash s . bound) (bounded (c:string-hash s) bound))
    (define (string-ci-hash s . bound) (bounded (c:string-ci-hash s) bound))
    (define (hash-by-identity obj . bound)
      (bounded (c:default-hash obj) bound))))

;; SRFI 125 and SRFI 128 under a name that says what they are.
(define-library (hash-tables)
  (import (srfi 125) (srfi 128))
  (export make-hash-table hash-table hash-table-unfold alist->hash-table
          hash-table? hash-table-contains? hash-table-exists?
          hash-table-empty? hash-table=? hash-table-mutable? hash-table-ref
          hash-table-ref/default hash-table-set! hash-table-delete!
          hash-table-intern! hash-table-update! hash-table-update!/default
          hash-table-pop! hash-table-clear! hash-table-size hash-table-keys
          hash-table-values hash-table-entries hash-table-find
          hash-table-count hash-table-map hash-table-for-each hash-table-walk
          hash-table-map! hash-table-map->list hash-table-fold
          hash-table-prune! hash-table-copy hash-table-empty-copy
          hash-table->alist hash-table-union! hash-table-merge!
          hash-table-intersection! hash-table-difference! hash-table-xor!
          hash string-hash string-ci-hash hash-by-identity
          hash-table-equivalence-function hash-table-hash-function
          comparator? comparator-ordered? comparator-hashable?
          make-comparator make-pair-comparator make-list-comparator
          make-vector-comparator make-eq-comparator make-eqv-comparator
          make-equal-comparator boolean-hash char-hash char-ci-hash
          symbol-hash number-hash make-default-comparator default-hash
          comparator-register-default! comparator-type-test-predicate
          comparator-equality-predicate comparator-ordering-predicate
          comparator-hash-function comparator-test-type comparator-check-type
          comparator-hash hash-bound hash-salt =? <? >? <=? >=?
          comparator-if<=>))
