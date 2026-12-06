vec_sum <- function(n) {
    acc <- 0
    for (i in 1:n) {
        acc <- acc + i * 2
    }
    return(acc)
}

main <- function() {
    r <- vec_sum(10)
    print(r)
    return(0)
}
