// rustc hello.rs && ./hello
fn main() {
    let name = std::env::args().nth(1).unwrap_or_else(|| "exs".to_string());
    println!("Hello, {}! 1 + 2 + ... + 10 = {}", name, (1..=10).sum::<i32>());
}
