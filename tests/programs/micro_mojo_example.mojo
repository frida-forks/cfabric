fn gcd(a: Int, b: Int) -> Int:
    var x = a
    var y = b
    while y != 0:
        var t = x % y
        x = y
        y = t
    return x

fn main():
    var s: Int = 0
    for i in range(1, 11):
        s += i * i
    print(s)
    print(gcd(48, 18))
