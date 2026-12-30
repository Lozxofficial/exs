use crate::fmt::{Debug, Display};
use crate::boxed::Box;
use crate::string::String;

pub trait Error: Debug + Display {
    fn source(&self) -> Option<&(dyn Error + 'static)> { None }
    fn description(&self) -> &str { "description() is deprecated; use Display" }
}
impl<'a, E: Error + 'a> From<E> for Box<dyn Error + 'a> { fn from(e: E) -> Box<dyn Error + 'a> { Box::new(e) } }
#[derive(Debug)]
struct StringError(String);
impl Display for StringError { fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { Display::fmt(&self.0, f) } }
impl Error for StringError {}
impl<'a> From<String> for Box<dyn Error + 'a> { fn from(s: String) -> Box<dyn Error + 'a> { Box::new(StringError(s)) } }
impl<'a, 'b> From<&'b str> for Box<dyn Error + 'a> { fn from(s: &'b str) -> Box<dyn Error + 'a> { Box::new(StringError(String::from(s))) } }
impl Error for crate::num::ParseIntError {}
impl Error for crate::num::ParseFloatError {}
impl Error for crate::str::Utf8Error {}
impl Error for crate::string::FromUtf8Error {}
impl Error for crate::fmt::Error {}
