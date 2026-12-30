// The Rust standard library for exs: the root of `std` (also reachable as
// `core` and `alloc`). rustc parses this before every program. The compiler
// knows a few items by their #[lang = "..."] names (Option, String, the
// operator traits...) and the helper functions that formatting and panics
// lower to (fmt::__fmt_display, panicking::panic_fmt...). Everything else is
// ordinary Rust, compiled with the program.
//
// What is different from the real std: values are never dropped (Drop impls
// don't run and memory is not freed), there is no borrow checker, HashMap
// iterates in insertion order, and threads are not supported.

pub mod intrinsics;
pub mod marker;
pub mod ops;
pub mod cmp;
pub mod clone;
pub mod default;
pub mod convert;
pub mod mem;
pub mod ptr;
pub mod option;
pub mod result;
pub mod panicking;
pub mod process;
pub mod alloc;
pub mod boxed;
pub mod iter;
pub mod slice;
pub mod vec;
pub mod str;
pub mod string;
pub mod char;
pub mod num;
pub mod fmt;
pub mod hash;
pub mod collections;
pub mod rc;
pub mod cell;
pub mod io;
pub mod env;
pub mod time;
pub mod thread;
pub mod fs;
pub mod f64;
pub mod f32;
pub mod error;
pub mod sync;
pub mod any;
pub mod borrow;
pub mod array;
pub mod tuple;
pub mod panic;
// Only `mod` items and the prelude live here: in this file a module like
// `str` or `f64` would hide the primitive type of the same name.

pub mod prelude {
    pub use crate::marker::{Copy, Send, Sized, Sync};
    pub use crate::ops::{Drop, Fn, FnMut, FnOnce};
    pub use crate::mem::drop;
    pub use crate::boxed::Box;
    pub use crate::clone::Clone;
    pub use crate::cmp::{Eq, Ord, PartialEq, PartialOrd};
    pub use crate::convert::{AsMut, AsRef, From, Into, TryFrom, TryInto};
    pub use crate::default::Default;
    pub use crate::iter::{DoubleEndedIterator, ExactSizeIterator, Extend, FromIterator, IntoIterator, Iterator};
    pub use crate::option::Option::{self, None, Some};
    pub use crate::result::Result::{self, Err, Ok};
    pub use crate::string::{String, ToString};
    pub use crate::vec::Vec;
    pub use crate::str::FromStr;
    pub mod v1 {
        pub use crate::prelude::*;
    }
    pub mod rust_2021 {
        pub use crate::prelude::*;
    }
}

// C functions from the runtime (rt.c) and the exs C library
pub mod sys;
