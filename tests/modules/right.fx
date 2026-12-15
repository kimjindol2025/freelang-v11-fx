(export value result)
(define $value 8)
(defn helper [$value] (+ $value 2))
(defn result [$n] (+ (helper $n) $value))
