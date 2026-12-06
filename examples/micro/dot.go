package main

func dot(n int64) int64 {
    acc := 0
    for i := 0; i < n; i++ {
        acc += (i + 1) * (i + 2)
    }
    return acc
}

func main() int32 {
    r := dot(5)
    fmt.Println(r)
    return 0
}
