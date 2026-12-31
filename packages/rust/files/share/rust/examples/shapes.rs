// Traits, enums, generics and closures.
trait Shape {
    fn area(&self) -> f64;
    fn name(&self) -> String;
}

#[derive(Debug, Clone, Copy)]
struct Circle { r: f64 }
#[derive(Debug, Clone, Copy)]
struct Rect { w: f64, h: f64 }

impl Shape for Circle {
    fn area(&self) -> f64 { std::f64::consts::PI * self.r * self.r }
    fn name(&self) -> String { format!("circle r={}", self.r) }
}
impl Shape for Rect {
    fn area(&self) -> f64 { self.w * self.h }
    fn name(&self) -> String { format!("rect {}x{}", self.w, self.h) }
}

fn largest<'a>(shapes: &'a [Box<dyn Shape>]) -> Option<&'a Box<dyn Shape>> {
    shapes.iter().max_by(|a, b| a.area().partial_cmp(&b.area()).unwrap())
}

fn main() {
    let shapes: Vec<Box<dyn Shape>> = vec![Box::new(Circle { r: 1.5 }), Box::new(Rect { w: 2.0, h: 3.0 })];
    for s in &shapes {
        println!("{:<12} area {:.3}", s.name(), s.area());
    }
    if let Some(s) = largest(&shapes) {
        println!("largest: {}", s.name());
    }
    let total: f64 = shapes.iter().map(|s| s.area()).sum();
    println!("total area {:.2}", total);
}
