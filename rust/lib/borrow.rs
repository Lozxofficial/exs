pub trait Borrow<Borrowed: ?Sized> { fn borrow(&self) -> &Borrowed; }
pub trait BorrowMut<Borrowed: ?Sized>: Borrow<Borrowed> { fn borrow_mut(&mut self) -> &mut Borrowed; }
impl<T: ?Sized> Borrow<T> for T { fn borrow(&self) -> &T { self } }
impl<'a, T: ?Sized> Borrow<T> for &'a T { fn borrow(&self) -> &T { *self } }
impl<'a, T: ?Sized> Borrow<T> for &'a mut T { fn borrow(&self) -> &T { &**self } }
impl<T: ?Sized> BorrowMut<T> for T { fn borrow_mut(&mut self) -> &mut T { self } }

pub trait ToOwned {
    type Owned;
    fn to_owned(&self) -> Self::Owned;
}
impl<T: Clone> ToOwned for T { type Owned = T; fn to_owned(&self) -> T { self.clone() } }
impl ToOwned for str { type Owned = crate::string::String; fn to_owned(&self) -> crate::string::String { crate::string::String::from(self) } }
impl<T: Clone> ToOwned for [T] { type Owned = crate::vec::Vec<T>; fn to_owned(&self) -> crate::vec::Vec<T> { self.to_vec() } }

pub enum Cow<'a, B: ?Sized + ToOwned + 'a> { Borrowed(&'a B), Owned(<B as ToOwned>::Owned) }
impl<'a, B: ?Sized + ToOwned> Cow<'a, B> where B::Owned: Borrow<B> {
    pub fn into_owned(self) -> B::Owned { match self { Cow::Borrowed(b) => b.to_owned(), Cow::Owned(o) => o } }
    pub fn is_borrowed(&self) -> bool { match self { Cow::Borrowed(_) => true, Cow::Owned(_) => false } }
    pub fn is_owned(&self) -> bool { !self.is_borrowed() }
    pub fn to_mut(&mut self) -> &mut B::Owned {
        if let Cow::Borrowed(b) = self { *self = Cow::Owned(b.to_owned()); }
        match self { Cow::Owned(o) => o, Cow::Borrowed(_) => crate::intrinsics::unreachable() }
    }
}
impl<'a, B: ?Sized + ToOwned> crate::ops::Deref for Cow<'a, B> where B::Owned: Borrow<B> {
    type Target = B;
    fn deref(&self) -> &B { match self { Cow::Borrowed(b) => *b, Cow::Owned(o) => o.borrow() } }
}
impl<'a, B: ?Sized + ToOwned + crate::fmt::Display> crate::fmt::Display for Cow<'a, B> where B::Owned: Borrow<B> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { crate::fmt::Display::fmt(&**self, f) }
}
impl<'a, B: ?Sized + ToOwned + crate::fmt::Debug> crate::fmt::Debug for Cow<'a, B> where B::Owned: Borrow<B> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { crate::fmt::Debug::fmt(&**self, f) }
}
impl<'a> From<&'a str> for Cow<'a, str> { fn from(s: &'a str) -> Cow<'a, str> { Cow::Borrowed(s) } }
impl<'a> From<crate::string::String> for Cow<'a, str> { fn from(s: crate::string::String) -> Cow<'a, str> { Cow::Owned(s) } }
