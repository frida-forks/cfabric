local function ema(n)
    local acc = 0
    for i = 1, n do
        acc = (acc + i * 16) / 2
    end
    return acc
end

function main()
    local r = ema(8)
    print(r)
    return 0
end
