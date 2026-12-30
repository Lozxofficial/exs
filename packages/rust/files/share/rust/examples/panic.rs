// A panic ends the program with exit status 101, as with Rust on other systems.
fn main() {
    let v = vec![1, 2, 3];
    let i = v.len();
    println!("about to read v[{}]", i);
    println!("{}", v[i]);
}
