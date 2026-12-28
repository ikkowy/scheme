; Run with the sample module added, which defines (sample).
(import (scheme base) (scheme write) (sample))
(write (sample-map twice '(1 2 3)))
(newline)
