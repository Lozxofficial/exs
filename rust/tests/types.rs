// Structs, enums, traits, generics, dyn, closures, iterators.
use std::collections::HashMap;
use std::fmt;

#[derive(Debug, Clone, Copy, PartialEq)]
struct Point {
    x: i32,
    y: i32,
}

impl Point {
    fn new(x: i32, y: i32) -> Self {
        Point { x, y }
    }
    fn manhattan(&self) -> i32 {
        self.x.abs() + self.y.abs()
    }
}

impl std::ops::Add for Point {
    type Output = Point;
    fn add(self, o: Point) -> Point {
        Point::new(self.x + o.x, self.y + o.y)
    }
}

impl fmt::Display for Point {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        write!(f, "({}, {})", self.x, self.y)
    }
}

#[derive(Debug, Clone, PartialEq)]
enum Shape {
    Circle { r: f64 },
    Rect(f64, f64),
    Empty,
}

trait Area {
    fn area(&self) -> f64;
    fn describe(&self) -> String {
        format!("area {:.2}", self.area())
    }
}

impl Area for Shape {
    fn area(&self) -> f64 {
        match self {
            Shape::Circle { r } => 3.14159 * r * r,
            Shape::Rect(w, h) => w * h,
            Shape::Empty => 0.0,
        }
    }
}

struct Square(f64);
impl Area for Square {
    fn area(&self) -> f64 {
        self.0 * self.0
    }
    fn describe(&self) -> String {
        format!("square of side {}", self.0)
    }
}

fn total_area(items: &[Box<dyn Area>]) -> f64 {
    items.iter().map(|s| s.area()).sum()
}

fn largest<T: PartialOrd + Copy>(xs: &[T]) -> T {
    let mut m = xs[0];
    for &x in xs {
        if x > m {
            m = x;
        }
    }
    m
}

struct Counter {
    n: u32,
}
impl Iterator for Counter {
    type Item = u32;
    fn next(&mut self) -> Option<u32> {
        if self.n < 5 {
            self.n += 1;
            Some(self.n)
        } else {
            None
        }
    }
}

fn apply<F: Fn(i32) -> i32>(f: F, v: i32) -> i32 {
    f(v)
}

fn make_adder(k: i32) -> impl Fn(i32) -> i32 {
    move |x| x + k
}

fn boxed_mul(k: i32) -> Box<dyn Fn(i32) -> i32> {
    Box::new(move |x| x * k)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
enum Suit {
    Hearts,
    Spades,
}

fn main() {
    let p = Point::new(3, -4);
    let q = p + Point { x: 1, y: 1 };
    println!("{} {:?} {}", p, q, p.manhattan());
    println!("{:#?}", q);
    println!("{}", p == Point::new(3, -4));

    let shapes = vec![Shape::Circle { r: 1.0 }, Shape::Rect(2.0, 3.5), Shape::Empty];
    for s in &shapes {
        println!("{:?} -> {}", s, s.describe());
    }
    let boxed: Vec<Box<dyn Area>> = vec![Box::new(Shape::Rect(1.0, 2.0)), Box::new(Square(3.0))];
    println!("total {:.3}", total_area(&boxed));
    println!("{}", boxed[1].describe());

    println!("{} {} {}", largest(&[3, 9, 2]), largest(&[1.5, -2.0]), largest(&['x', 'b']));

    let c = Counter { n: 0 };
    let v: Vec<u32> = c.zip(Counter { n: 2 }).map(|(a, b)| a * b).filter(|x| x % 3 == 0).collect();
    println!("{:?}", v);
    let s: u32 = Counter { n: 0 }.take_while(|&x| x < 4).sum();
    println!("sum {}", s);

    let add5 = make_adder(5);
    let triple = boxed_mul(3);
    println!("{} {} {}", apply(&add5, 1), triple(7), apply(|x| x * x, 9));
    let mut count = 0;
    let mut inc = || count += 2;
    inc();
    inc();
    println!("count {}", count);

    let words = vec!["apple", "bob", "kayak", "rust", "level"];
    let pals: Vec<&str> = words.iter().filter(|w| w.chars().rev().collect::<String>() == **w).cloned().collect();
    println!("{:?}", pals);
    let lens: Vec<usize> = words.iter().map(|w| w.len()).collect();
    println!("{:?} max={:?} min={:?}", lens, lens.iter().max(), lens.iter().min());
    let (even, odd): (Vec<i32>, Vec<i32>) = (1..=10).partition(|x| x % 2 == 0);
    println!("{:?} {:?}", even, odd);
    println!("{:?}", (1..4).flat_map(|i| (0..i).map(move |j| i * 10 + j)).collect::<Vec<_>>());
    println!("{:?}", [5, 3, 8, 1].iter().enumerate().skip(1).step_by(2).collect::<Vec<_>>());
    println!("{}", (1..=5).fold(String::new(), |acc, x| acc + &x.to_string() + ","));
    println!("{:?}", "a,b,,c".split(',').collect::<Vec<_>>());
    println!("{:?}", vec![3, 1, 2].iter().rev().chain([9, 8].iter()).collect::<Vec<_>>());
    println!("{}", (1..=4).any(|x| x == 3) && (1..=4).all(|x| x > 0));
    println!("{:?} {:?}", (1..10).position(|x| x * x > 20), [1, 2, 3].iter().find(|&&x| x > 5));

    let mut m: HashMap<String, i32> = HashMap::new();
    for w in "one two three two one two".split_whitespace() {
        *m.entry(w.to_string()).or_insert(0) += 1;
    }
    let mut keys: Vec<_> = m.iter().collect();
    keys.sort();
    println!("{:?}", keys);
    println!("{:?} {}", m.get("two"), m.contains_key("four"));

    let mut cards = vec![Suit::Spades, Suit::Hearts, Suit::Spades];
    cards.sort();
    cards.dedup();
    println!("{:?}", cards);

    let mut v2 = vec![5, 1, 4, 2, 3];
    v2.sort_by(|a, b| b.cmp(a));
    v2.retain(|&x| x != 4);
    v2.insert(1, 10);
    println!("{:?} {} {:?}", v2, v2.contains(&10), v2.iter().position(|&x| x == 2));
    let mut grid = vec![vec![0; 3]; 2];
    grid[1][2] = 7;
    println!("{:?}", grid);
    let t: Vec<String> = vec![1, 2, 3].into_iter().map(|x| format!("<{}>", x)).collect();
    println!("{}", t.join("-"));

    let opt: Option<i32> = Some(4);
    println!("{:?} {:?} {}", opt.map(|x| x * 2), opt.and_then(|x| if x > 5 { Some(x) } else { None }), opt.unwrap_or(0));
    if let Some(x) = opt {
        println!("got {}", x);
    }
    let r: Result<i32, String> = "42".parse::<i32>().map_err(|e| e.to_string());
    println!("{:?} {:?}", r, "x".parse::<i32>().is_err());
    match shapes.get(1) {
        Some(Shape::Rect(w, _)) if *w > 1.0 => println!("wide rect"),
        Some(_) => println!("other"),
        None => println!("none"),
    }
}
