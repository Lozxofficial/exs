pub trait Any { fn type_name(&self) -> &'static str; }
impl<T: ?Sized> Any for T { fn type_name(&self) -> &'static str { crate::intrinsics::type_name::<T>() } }
pub fn type_name<T: ?Sized>() -> &'static str { crate::intrinsics::type_name::<T>() }
pub fn type_name_of_val<T: ?Sized>(_v: &T) -> &'static str { crate::intrinsics::type_name::<T>() }
