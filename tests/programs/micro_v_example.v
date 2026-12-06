module main

fn sum_sq(n int) int {
	mut acc := 0
	for i in 1..n + 1 {
		acc += i * i
	}
	return acc
}

fn gcd(a int, b int) int {
	mut x := a
	mut y := b
	for y != 0 {
		t := x % y
		x = y
		y = t
	}
	return x
}

fn main() {
	println(sum_sq(10))
	println(gcd(48, 18))
}
