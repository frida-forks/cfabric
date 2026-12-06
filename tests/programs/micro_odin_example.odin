package main

import "core:fmt"

gcd :: proc(a, b: int) -> int {
    x := a
    y := b
    for y != 0 {
        t := x % y
        x = y
        y = t
    }
    return x
}

main :: proc() {
    sum := 0
    for i in 1..=10 {
        sum += i * i
    }
    fmt.println(sum)
    fmt.println(gcd(48, 18))
}
