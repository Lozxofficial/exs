// Trait impls for tuples of 1 to 8 elements (generated text: this std has
// no macro_rules).
use crate::cmp::Ordering;
use crate::option::Option::{self, Some};

impl<A: PartialEq> PartialEq for (A,) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 }
}
impl<A: Eq> Eq for (A,) {}
impl<A: PartialOrd> PartialOrd for (A,) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        self.0.partial_cmp(&other.0)
    }
}
impl<A: Ord> Ord for (A,) {
    fn cmp(&self, other: &Self) -> Ordering {
        self.0.cmp(&other.0)
    }
}
impl<A: Clone> Clone for (A,) {
    fn clone(&self) -> Self { (self.0.clone(),) }
}
impl<A: Copy> Copy for (A,) {}
impl<A: Default> Default for (A,) {
    fn default() -> Self { (Default::default(),) }
}
impl<A: crate::fmt::Debug> crate::fmt::Debug for (A,) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).finish()
    }
}
impl<A: crate::hash::Hash> crate::hash::Hash for (A,) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); }
}

impl<A: PartialEq, B: PartialEq> PartialEq for (A, B) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 }
}
impl<A: Eq, B: Eq> Eq for (A, B) {}
impl<A: PartialOrd, B: PartialOrd> PartialOrd for (A, B) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        self.1.partial_cmp(&other.1)
    }
}
impl<A: Ord, B: Ord> Ord for (A, B) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        self.1.cmp(&other.1)
    }
}
impl<A: Clone, B: Clone> Clone for (A, B) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone()) }
}
impl<A: Copy, B: Copy> Copy for (A, B) {}
impl<A: Default, B: Default> Default for (A, B) {
    fn default() -> Self { (Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug> crate::fmt::Debug for (A, B) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash> crate::hash::Hash for (A, B) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq> PartialEq for (A, B, C) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 }
}
impl<A: Eq, B: Eq, C: Eq> Eq for (A, B, C) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd> PartialOrd for (A, B, C) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        self.2.partial_cmp(&other.2)
    }
}
impl<A: Ord, B: Ord, C: Ord> Ord for (A, B, C) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        self.2.cmp(&other.2)
    }
}
impl<A: Clone, B: Clone, C: Clone> Clone for (A, B, C) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone()) }
}
impl<A: Copy, B: Copy, C: Copy> Copy for (A, B, C) {}
impl<A: Default, B: Default, C: Default> Default for (A, B, C) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug> crate::fmt::Debug for (A, B, C) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash> crate::hash::Hash for (A, B, C) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq, D: PartialEq> PartialEq for (A, B, C, D) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 && self.3 == other.3 }
}
impl<A: Eq, B: Eq, C: Eq, D: Eq> Eq for (A, B, C, D) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd, D: PartialOrd> PartialOrd for (A, B, C, D) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        match self.2.partial_cmp(&other.2) { Some(Ordering::Equal) => {} c => return c, }
        self.3.partial_cmp(&other.3)
    }
}
impl<A: Ord, B: Ord, C: Ord, D: Ord> Ord for (A, B, C, D) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        match self.2.cmp(&other.2) { Ordering::Equal => {} c => return c, }
        self.3.cmp(&other.3)
    }
}
impl<A: Clone, B: Clone, C: Clone, D: Clone> Clone for (A, B, C, D) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone(), self.3.clone()) }
}
impl<A: Copy, B: Copy, C: Copy, D: Copy> Copy for (A, B, C, D) {}
impl<A: Default, B: Default, C: Default, D: Default> Default for (A, B, C, D) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug, D: crate::fmt::Debug> crate::fmt::Debug for (A, B, C, D) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).field(&self.3).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash, D: crate::hash::Hash> crate::hash::Hash for (A, B, C, D) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); self.3.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq, D: PartialEq, E: PartialEq> PartialEq for (A, B, C, D, E) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 && self.3 == other.3 && self.4 == other.4 }
}
impl<A: Eq, B: Eq, C: Eq, D: Eq, E: Eq> Eq for (A, B, C, D, E) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd, D: PartialOrd, E: PartialOrd> PartialOrd for (A, B, C, D, E) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        match self.2.partial_cmp(&other.2) { Some(Ordering::Equal) => {} c => return c, }
        match self.3.partial_cmp(&other.3) { Some(Ordering::Equal) => {} c => return c, }
        self.4.partial_cmp(&other.4)
    }
}
impl<A: Ord, B: Ord, C: Ord, D: Ord, E: Ord> Ord for (A, B, C, D, E) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        match self.2.cmp(&other.2) { Ordering::Equal => {} c => return c, }
        match self.3.cmp(&other.3) { Ordering::Equal => {} c => return c, }
        self.4.cmp(&other.4)
    }
}
impl<A: Clone, B: Clone, C: Clone, D: Clone, E: Clone> Clone for (A, B, C, D, E) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone(), self.3.clone(), self.4.clone()) }
}
impl<A: Copy, B: Copy, C: Copy, D: Copy, E: Copy> Copy for (A, B, C, D, E) {}
impl<A: Default, B: Default, C: Default, D: Default, E: Default> Default for (A, B, C, D, E) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug, D: crate::fmt::Debug, E: crate::fmt::Debug> crate::fmt::Debug for (A, B, C, D, E) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).field(&self.3).field(&self.4).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash, D: crate::hash::Hash, E: crate::hash::Hash> crate::hash::Hash for (A, B, C, D, E) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); self.3.hash(state); self.4.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq, D: PartialEq, E: PartialEq, F: PartialEq> PartialEq for (A, B, C, D, E, F) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 && self.3 == other.3 && self.4 == other.4 && self.5 == other.5 }
}
impl<A: Eq, B: Eq, C: Eq, D: Eq, E: Eq, F: Eq> Eq for (A, B, C, D, E, F) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd, D: PartialOrd, E: PartialOrd, F: PartialOrd> PartialOrd for (A, B, C, D, E, F) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        match self.2.partial_cmp(&other.2) { Some(Ordering::Equal) => {} c => return c, }
        match self.3.partial_cmp(&other.3) { Some(Ordering::Equal) => {} c => return c, }
        match self.4.partial_cmp(&other.4) { Some(Ordering::Equal) => {} c => return c, }
        self.5.partial_cmp(&other.5)
    }
}
impl<A: Ord, B: Ord, C: Ord, D: Ord, E: Ord, F: Ord> Ord for (A, B, C, D, E, F) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        match self.2.cmp(&other.2) { Ordering::Equal => {} c => return c, }
        match self.3.cmp(&other.3) { Ordering::Equal => {} c => return c, }
        match self.4.cmp(&other.4) { Ordering::Equal => {} c => return c, }
        self.5.cmp(&other.5)
    }
}
impl<A: Clone, B: Clone, C: Clone, D: Clone, E: Clone, F: Clone> Clone for (A, B, C, D, E, F) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone(), self.3.clone(), self.4.clone(), self.5.clone()) }
}
impl<A: Copy, B: Copy, C: Copy, D: Copy, E: Copy, F: Copy> Copy for (A, B, C, D, E, F) {}
impl<A: Default, B: Default, C: Default, D: Default, E: Default, F: Default> Default for (A, B, C, D, E, F) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug, D: crate::fmt::Debug, E: crate::fmt::Debug, F: crate::fmt::Debug> crate::fmt::Debug for (A, B, C, D, E, F) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).field(&self.3).field(&self.4).field(&self.5).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash, D: crate::hash::Hash, E: crate::hash::Hash, F: crate::hash::Hash> crate::hash::Hash for (A, B, C, D, E, F) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); self.3.hash(state); self.4.hash(state); self.5.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq, D: PartialEq, E: PartialEq, F: PartialEq, G: PartialEq> PartialEq for (A, B, C, D, E, F, G) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 && self.3 == other.3 && self.4 == other.4 && self.5 == other.5 && self.6 == other.6 }
}
impl<A: Eq, B: Eq, C: Eq, D: Eq, E: Eq, F: Eq, G: Eq> Eq for (A, B, C, D, E, F, G) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd, D: PartialOrd, E: PartialOrd, F: PartialOrd, G: PartialOrd> PartialOrd for (A, B, C, D, E, F, G) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        match self.2.partial_cmp(&other.2) { Some(Ordering::Equal) => {} c => return c, }
        match self.3.partial_cmp(&other.3) { Some(Ordering::Equal) => {} c => return c, }
        match self.4.partial_cmp(&other.4) { Some(Ordering::Equal) => {} c => return c, }
        match self.5.partial_cmp(&other.5) { Some(Ordering::Equal) => {} c => return c, }
        self.6.partial_cmp(&other.6)
    }
}
impl<A: Ord, B: Ord, C: Ord, D: Ord, E: Ord, F: Ord, G: Ord> Ord for (A, B, C, D, E, F, G) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        match self.2.cmp(&other.2) { Ordering::Equal => {} c => return c, }
        match self.3.cmp(&other.3) { Ordering::Equal => {} c => return c, }
        match self.4.cmp(&other.4) { Ordering::Equal => {} c => return c, }
        match self.5.cmp(&other.5) { Ordering::Equal => {} c => return c, }
        self.6.cmp(&other.6)
    }
}
impl<A: Clone, B: Clone, C: Clone, D: Clone, E: Clone, F: Clone, G: Clone> Clone for (A, B, C, D, E, F, G) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone(), self.3.clone(), self.4.clone(), self.5.clone(), self.6.clone()) }
}
impl<A: Copy, B: Copy, C: Copy, D: Copy, E: Copy, F: Copy, G: Copy> Copy for (A, B, C, D, E, F, G) {}
impl<A: Default, B: Default, C: Default, D: Default, E: Default, F: Default, G: Default> Default for (A, B, C, D, E, F, G) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug, D: crate::fmt::Debug, E: crate::fmt::Debug, F: crate::fmt::Debug, G: crate::fmt::Debug> crate::fmt::Debug for (A, B, C, D, E, F, G) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).field(&self.3).field(&self.4).field(&self.5).field(&self.6).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash, D: crate::hash::Hash, E: crate::hash::Hash, F: crate::hash::Hash, G: crate::hash::Hash> crate::hash::Hash for (A, B, C, D, E, F, G) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); self.3.hash(state); self.4.hash(state); self.5.hash(state); self.6.hash(state); }
}

impl<A: PartialEq, B: PartialEq, C: PartialEq, D: PartialEq, E: PartialEq, F: PartialEq, G: PartialEq, H: PartialEq> PartialEq for (A, B, C, D, E, F, G, H) {
    fn eq(&self, other: &Self) -> bool { self.0 == other.0 && self.1 == other.1 && self.2 == other.2 && self.3 == other.3 && self.4 == other.4 && self.5 == other.5 && self.6 == other.6 && self.7 == other.7 }
}
impl<A: Eq, B: Eq, C: Eq, D: Eq, E: Eq, F: Eq, G: Eq, H: Eq> Eq for (A, B, C, D, E, F, G, H) {}
impl<A: PartialOrd, B: PartialOrd, C: PartialOrd, D: PartialOrd, E: PartialOrd, F: PartialOrd, G: PartialOrd, H: PartialOrd> PartialOrd for (A, B, C, D, E, F, G, H) {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        match self.0.partial_cmp(&other.0) { Some(Ordering::Equal) => {} c => return c, }
        match self.1.partial_cmp(&other.1) { Some(Ordering::Equal) => {} c => return c, }
        match self.2.partial_cmp(&other.2) { Some(Ordering::Equal) => {} c => return c, }
        match self.3.partial_cmp(&other.3) { Some(Ordering::Equal) => {} c => return c, }
        match self.4.partial_cmp(&other.4) { Some(Ordering::Equal) => {} c => return c, }
        match self.5.partial_cmp(&other.5) { Some(Ordering::Equal) => {} c => return c, }
        match self.6.partial_cmp(&other.6) { Some(Ordering::Equal) => {} c => return c, }
        self.7.partial_cmp(&other.7)
    }
}
impl<A: Ord, B: Ord, C: Ord, D: Ord, E: Ord, F: Ord, G: Ord, H: Ord> Ord for (A, B, C, D, E, F, G, H) {
    fn cmp(&self, other: &Self) -> Ordering {
        match self.0.cmp(&other.0) { Ordering::Equal => {} c => return c, }
        match self.1.cmp(&other.1) { Ordering::Equal => {} c => return c, }
        match self.2.cmp(&other.2) { Ordering::Equal => {} c => return c, }
        match self.3.cmp(&other.3) { Ordering::Equal => {} c => return c, }
        match self.4.cmp(&other.4) { Ordering::Equal => {} c => return c, }
        match self.5.cmp(&other.5) { Ordering::Equal => {} c => return c, }
        match self.6.cmp(&other.6) { Ordering::Equal => {} c => return c, }
        self.7.cmp(&other.7)
    }
}
impl<A: Clone, B: Clone, C: Clone, D: Clone, E: Clone, F: Clone, G: Clone, H: Clone> Clone for (A, B, C, D, E, F, G, H) {
    fn clone(&self) -> Self { (self.0.clone(), self.1.clone(), self.2.clone(), self.3.clone(), self.4.clone(), self.5.clone(), self.6.clone(), self.7.clone()) }
}
impl<A: Copy, B: Copy, C: Copy, D: Copy, E: Copy, F: Copy, G: Copy, H: Copy> Copy for (A, B, C, D, E, F, G, H) {}
impl<A: Default, B: Default, C: Default, D: Default, E: Default, F: Default, G: Default, H: Default> Default for (A, B, C, D, E, F, G, H) {
    fn default() -> Self { (Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default(), Default::default()) }
}
impl<A: crate::fmt::Debug, B: crate::fmt::Debug, C: crate::fmt::Debug, D: crate::fmt::Debug, E: crate::fmt::Debug, F: crate::fmt::Debug, G: crate::fmt::Debug, H: crate::fmt::Debug> crate::fmt::Debug for (A, B, C, D, E, F, G, H) {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.debug_tuple("").field(&self.0).field(&self.1).field(&self.2).field(&self.3).field(&self.4).field(&self.5).field(&self.6).field(&self.7).finish()
    }
}
impl<A: crate::hash::Hash, B: crate::hash::Hash, C: crate::hash::Hash, D: crate::hash::Hash, E: crate::hash::Hash, F: crate::hash::Hash, G: crate::hash::Hash, H: crate::hash::Hash> crate::hash::Hash for (A, B, C, D, E, F, G, H) {
    fn hash<HH: crate::hash::Hasher>(&self, state: &mut HH) { self.0.hash(state); self.1.hash(state); self.2.hash(state); self.3.hash(state); self.4.hash(state); self.5.hash(state); self.6.hash(state); self.7.hash(state); }
}
