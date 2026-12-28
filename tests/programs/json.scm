; Run with the module of SRFI 180 added.
(import (scheme base) (scheme write) (srfi 180))
(json-write (json-read (open-input-string " [1, {\"a\": null}] ")))
(newline)
(display (if (equal? (json-read (open-input-string "{\"b\":[true]}"))
                     '((b . #(#t))))
             "ok"
             "wrong"))
(newline)
