// Result and ?, custom errors, Rc/RefCell, strings, generic traits, modules.
use std::cell::RefCell;
use std::collections::{BTreeMap, HashSet, VecDeque};
use std::fmt;
use std::rc::Rc;

#[derive(Debug)]
enum CalcError {
    DivByZero,
    Parse(String),
    Unknown(char),
}

impl fmt::Display for CalcError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            CalcError::DivByZero => write!(f, "division by zero"),
            CalcError::Parse(s) => write!(f, "cannot parse {:?}", s),
            CalcError::Unknown(c) => write!(f, "unknown operator {}", c),
        }
    }
}

impl From<std::num::ParseIntError> for CalcError {
    fn from(e: std::num::ParseIntError) -> Self {
        CalcError::Parse(e.to_string())
    }
}

fn eval(expr: &str) -> Result<i64, CalcError> {
    let parts: Vec<&str> = expr.split(' ').collect();
    if parts.len() != 3 {
        return Err(CalcError::Parse(expr.to_string()));
    }
    let a: i64 = parts[0].parse()?;
    let b: i64 = parts[2].parse()?;
    let op = parts[1].chars().next().unwrap();
    match op {
        '+' => Ok(a + b),
        '-' => Ok(a - b),
        '*' => Ok(a * b),
        '/' => {
            if b == 0 {
                Err(CalcError::DivByZero)
            } else {
                Ok(a / b)
            }
        }
        c => Err(CalcError::Unknown(c)),
    }
}

fn sum_all(xs: &[&str]) -> Result<i64, Box<dyn std::error::Error>> {
    let mut t = 0;
    for x in xs {
        t += x.trim().parse::<i64>()?;
    }
    Ok(t)
}

fn first_even(v: &[i32]) -> Option<i32> {
    let x = v.iter().find(|&&x| x % 2 == 0)?;
    Some(*x * 100)
}

mod geometry {
    pub mod shapes {
        #[derive(Debug, Default, Clone)]
        pub struct Rect {
            pub w: u32,
            pub h: u32,
        }
        impl Rect {
            pub fn square(s: u32) -> Self {
                Rect { w: s, h: s }
            }
            pub fn area(&self) -> u32 {
                self.w * self.h
            }
        }
    }
    pub fn double(r: &shapes::Rect) -> shapes::Rect {
        shapes::Rect { w: r.w * 2, ..r.clone() }
    }
}
use geometry::shapes::Rect;

#[derive(Debug)]
struct Node {
    val: i32,
    children: Vec<Rc<RefCell<Node>>>,
}

fn tree_sum(n: &Rc<RefCell<Node>>) -> i32 {
    let node = n.borrow();
    node.val + node.children.iter().map(|c| tree_sum(c)).sum::<i32>()
}

trait Stack<T> {
    fn push_item(&mut self, t: T);
    fn pop_item(&mut self) -> Option<T>;
    fn peek_item(&self) -> Option<&T>;
    fn size(&self) -> usize;
    fn is_empty_stack(&self) -> bool {
        self.size() == 0
    }
}

impl<T> Stack<T> for Vec<T> {
    fn push_item(&mut self, t: T) {
        self.push(t)
    }
    fn pop_item(&mut self) -> Option<T> {
        self.pop()
    }
    fn peek_item(&self) -> Option<&T> {
        self.last()
    }
    fn size(&self) -> usize {
        self.len()
    }
}

fn balanced(s: &str) -> bool {
    let mut st: Vec<char> = Vec::new();
    for c in s.chars() {
        match c {
            '(' | '[' | '{' => st.push_item(c),
            ')' | ']' | '}' => {
                let want = match c {
                    ')' => '(',
                    ']' => '[',
                    _ => '{',
                };
                if st.pop_item() != Some(want) {
                    return false;
                }
            }
            _ => {}
        }
    }
    st.is_empty_stack()
}

struct Matrix<const R: usize, const C: usize> {
    d: [[i32; C]; R],
}

impl<const R: usize, const C: usize> Matrix<R, C> {
    fn transpose(&self) -> Matrix<C, R> {
        let mut d = [[0; R]; C];
        for i in 0..R {
            for j in 0..C {
                d[j][i] = self.d[i][j];
            }
        }
        Matrix { d }
    }
}

fn main() {
    for e in ["6 * 7", "10 / 0", "x + 1", "3 % 2", "12 - 30", "1 +"] {
        match eval(e) {
            Ok(v) => println!("{} = {}", e, v),
            Err(err) => println!("{} -> error: {} ({:?})", e, err, err),
        }
    }
    println!("{:?}", sum_all(&["1", " 2", "3 "]).unwrap());
    match sum_all(&["1", "zwei"]) {
        Ok(_) => println!("?"),
        Err(e) => println!("sum error: {}", e),
    }
    println!("{:?} {:?}", first_even(&[1, 3, 4, 6]), first_even(&[1, 3]));

    let r = Rect::square(3);
    let d = geometry::double(&r);
    println!("{:?} {} {:?} {}", r, r.area(), d, Rect::default().area());

    let leaf1 = Rc::new(RefCell::new(Node { val: 3, children: vec![] }));
    let leaf2 = Rc::new(RefCell::new(Node { val: 4, children: vec![] }));
    let root = Rc::new(RefCell::new(Node { val: 1, children: vec![leaf1.clone(), Rc::clone(&leaf2)] }));
    println!("sum {}", tree_sum(&root));
    leaf1.borrow_mut().val = 10;
    leaf2.borrow_mut().children.push(Rc::new(RefCell::new(Node { val: 100, children: vec![] })));
    println!("sum {} rc={}", tree_sum(&root), Rc::strong_count(&leaf1));
    let shared = Rc::new(RefCell::new(vec![1, 2]));
    let s2 = shared.clone();
    s2.borrow_mut().push(3);
    println!("{:?} len {}", shared.borrow(), shared.borrow().len());

    for s in ["([]{})", "(]", "((", "{[()()]}"] {
        println!("{} {}", s, balanced(s));
    }

    let text = "The quick brown fox jumps over the lazy dog";
    let upper: String = text.chars().filter(|c| c.is_alphabetic()).map(|c| c.to_ascii_uppercase()).take(10).collect();
    println!("{}", upper);
    println!("{}", text.replace("the", "a").to_lowercase());
    println!("{:?}", text.find("fox").map(|i| &text[i..i + 3]));
    println!("{}", text.split_whitespace().rev().collect::<Vec<_>>().join(" "));
    let mut words: Vec<&str> = text.split(' ').collect();
    words.sort_by_key(|w| (w.len(), w.to_lowercase()));
    println!("{:?}", words);
    println!("{} {} {}", text.starts_with("The"), text.ends_with("cat"), text.contains("brown"));
    println!("[{:>8}] [{:<8}] [{:^8}] [{:*^9}]", "ab", "cd", "ef", "mid");
    let s = String::from("héllo wörld");
    println!("{} {} {:?}", s.len(), s.chars().count(), s.char_indices().nth(2));
    println!("{}", s.bytes().filter(|b| *b > 127).count());
    let num = format!("{:08.3}|{:+}|{:x}|{:#b}", 3.14159, 42, 255u8, 5);
    println!("{}", num);
    println!("{:?}", "  padded\t\n".trim());
    println!("{:?}", "k=v;a=b".split(';').map(|kv| kv.split_once('=').unwrap()).collect::<Vec<_>>());

    let mut seen = HashSet::new();
    let dups: Vec<i32> = [1, 2, 3, 2, 1, 5].iter().filter(|x| !seen.insert(**x)).cloned().collect();
    println!("{:?}", dups);
    let mut bt = BTreeMap::new();
    for (i, w) in ["pear", "apple", "fig"].iter().enumerate() {
        bt.insert(*w, i);
    }
    println!("{:?} first={:?}", bt, bt.iter().next());
    let mut dq: VecDeque<i32> = VecDeque::new();
    dq.push_back(1);
    dq.push_back(2);
    dq.push_front(0);
    let front = dq.pop_front();
    println!("{:?} {:?} {:?}", dq, front, dq.back());

    let m = Matrix { d: [[1, 2, 3], [4, 5, 6]] };
    let t = m.transpose();
    println!("{:?}", t.d);

    let v: Vec<u64> = (1..=20).collect();
    let chunks: Vec<u64> = v.chunks(6).map(|c| c.iter().sum()).collect();
    println!("{:?} {:?}", chunks, v.windows(3).filter(|w| w[1] % 5 == 0).count());
    let mut arr = [9, 4, 7, 1];
    arr.sort_unstable();
    println!("{:?} {:?} {:?}", arr, arr.binary_search(&7), arr.iter().rev().take(2).collect::<Vec<_>>());
    let nested = vec![vec![1, 2], vec![], vec![3]];
    println!("{:?}", nested.into_iter().flatten().collect::<Vec<_>>());
    let total: Option<i32> = ["1", "2", "3"].iter().map(|s| s.parse::<i32>().ok()).sum();
    let bad: Result<Vec<i32>, _> = ["1", "x"].iter().map(|s| s.parse::<i32>()).collect();
    println!("{:?} {}", total, bad.is_err());

    let r = std::panic::catch_unwind(|| 1);
    println!("{}", r.is_ok());
    let v: Vec<i32> = Vec::new();
    if v.is_empty() {
        eprintln!("about to fail");
    }
    let idx = v.len() + 3;
    let arr2 = [1, 2, 3];
    println!("{}", arr2[idx]);
}
