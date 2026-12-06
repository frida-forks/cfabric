@hw
def fib(n: int) -> int:
    a = 0
    b = 1
    for i in range(n):
        c = a + b
        a = b
        b = c
    return a

def main() -> int:
    res = fib(10)
    print(res)
    return 0
