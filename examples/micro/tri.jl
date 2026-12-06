function tri_sum(n)
    acc = 0
    for i in 1:n
        acc += i
    end
    return acc
end

function main()
    r = tri_sum(12)
    println(r)
    return 0
end
