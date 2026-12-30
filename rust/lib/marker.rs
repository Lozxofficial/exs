#[lang = "Sized"] pub trait Sized {}
#[lang = "Copy"] pub trait Copy: crate::clone::Clone {}
#[lang = "Send"] pub trait Send {}
#[lang = "Sync"] pub trait Sync {}
pub trait Unpin {}

pub struct PhantomData<T: ?Sized>;
impl<T: ?Sized> Clone for PhantomData<T> { fn clone(&self) -> Self { PhantomData } }
impl<T: ?Sized> Copy for PhantomData<T> {}
impl<T: ?Sized> Default for PhantomData<T> { fn default() -> Self { PhantomData } }
impl<T: ?Sized> crate::fmt::Debug for PhantomData<T> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("PhantomData") }
}
