// integers, floats, control flow, functions, formatting
fn fib(n: u64) -> u64 { if n < 2 { n } else { fib(n - 1) + fib(n - 2) } }

fn gcd(a: i64, b: i64) -> i64 { if b == 0 { a } else { gcd(b, a % b) } }

fn main() {
    let x = 42;
    let y: i64 = -7;
    println!("x = {}, y = {}", x, y);
    println!("{} {} {}", x + 1, y * 3, x / 5);
    println!("fib(20) = {}", fib(20));
    println!("gcd = {}", gcd(1071, 462));
    let mut sum = 0;
    for i in 0..10 { sum += i; }
    println!("sum = {sum}");
    let mut n = 27u32;
    let mut steps = 0;
    while n != 1 { n = if n % 2 == 0 { n / 2 } else { 3 * n + 1 }; steps += 1; }
    println!("collatz steps: {}", steps);
    let f = 3.5f64;
    println!("{} {} {:.3} {}", f, f * 2.0, f / 3.0, 1.0 / 3.0);
    println!("{:>6}|{:<6}|{:^6}|{:06}|{:+}", 12, 34, 56, -78, 9);
    println!("{:x} {:X} {:#x} {:b} {:#o}", 255, 255, 255, 5, 8);
    println!("{:?} {:?} {:?}", "hi\n", 'c', 1.5);
    let t = (1, "two", 3.0);
    println!("{:?}", t);
    let arr = [1, 2, 3, 4];
    println!("{:?} len={}", arr, arr.len());
    let mut total = 0;
    'outer: for i in 0..5 {
        for j in 0..5 {
            if i * j > 6 { break 'outer; }
            total += i * j;
        }
    }
    println!("total {}", total);
    let label = match x { 0 => "zero", 1..=9 => "small", _ => "big" };
    println!("{}", label);
    let v = loop { break 5 * 5; };
    println!("loop value {}", v);
    println!("{}", i32::MAX);
    println!("{}", u64::MAX);
    println!("{}", -17 % 5);
    println!("{}", (-17i32).rem_euclid(5));
    println!("{}", 2i32.pow(10));
    println!("{} {}", 7.0f64.sqrt(), (2.0f64).powi(8));
    println!("{}", 0.1 + 0.2);
    println!("{}", 1e21);
    println!("{} {}", f64::MAX, f32::MIN_POSITIVE);
    println!("{}", 100000000.0f32);
    println!("{:e}", 1234.5);
    let c = 'Z';
    println!("{} {} {}", c as u32, (c as u8 + 1) as char, c.is_alphabetic());
    let b = true && !false;
    println!("{}", b);
}
