// Collections. HashMap keeps its entries in a Vec (in insertion order,
// until a removal moves the last entry into the hole) with an open-addressing
// index over it; BTreeMap is a sorted Vec.
pub use self::hash_map::HashMap;
pub use self::hash_set::HashSet;
pub use self::btree_map::BTreeMap;
pub use self::btree_set::BTreeSet;
pub use self::vec_deque::VecDeque;
pub use self::binary_heap::BinaryHeap;
pub use self::linked_list::LinkedList;

pub mod hash_map {
    use crate::borrow::Borrow;
    use crate::fmt;
    use crate::hash::{Hash, Hasher, DefaultHasher};
    use crate::ops::Index;
    use crate::option::Option::{self, None, Some};
    use crate::vec::Vec;

    fn hash_of<Q: Hash + ?Sized>(k: &Q) -> u64 { let mut h = DefaultHasher::new(); k.hash(&mut h); h.finish() }

    pub struct HashMap<K, V> { entries: Vec<(K, V)>, hashes: Vec<u64>, index: Vec<usize> }
    // index slots: 0 = empty, 1 = deleted, i + 2 = entries[i]

    impl<K, V> HashMap<K, V> {
        pub fn new() -> HashMap<K, V> { HashMap { entries: Vec::new(), hashes: Vec::new(), index: Vec::new() } }
        pub fn with_capacity(_n: usize) -> HashMap<K, V> { HashMap::new() }
        pub fn len(&self) -> usize { self.entries.len() }
        pub fn is_empty(&self) -> bool { self.entries.len() == 0 }
        pub fn capacity(&self) -> usize { self.index.len() / 2 }
        pub fn reserve(&mut self, _n: usize) {}
        pub fn shrink_to_fit(&mut self) {}
        pub fn clear(&mut self) { self.entries.clear(); self.hashes.clear(); self.index.clear(); }
        pub fn iter(&self) -> Iter<K, V> { Iter { it: self.entries.iter() } }
        pub fn iter_mut(&mut self) -> IterMut<K, V> { IterMut { it: self.entries.iter_mut() } }
        pub fn keys(&self) -> Keys<K, V> { Keys { it: self.entries.iter() } }
        pub fn values(&self) -> Values<K, V> { Values { it: self.entries.iter() } }
        pub fn values_mut(&mut self) -> ValuesMut<K, V> { ValuesMut { it: self.entries.iter_mut() } }
        pub fn into_keys(self) -> crate::iter::Map<crate::vec::IntoIter<(K, V)>, fn((K, V)) -> K> {
            fn first<K, V>(e: (K, V)) -> K { e.0 }
            self.entries.into_iter().map(first::<K, V> as fn((K, V)) -> K)
        }
        pub fn into_values(self) -> crate::iter::Map<crate::vec::IntoIter<(K, V)>, fn((K, V)) -> V> {
            fn second<K, V>(e: (K, V)) -> V { e.1 }
            self.entries.into_iter().map(second::<K, V> as fn((K, V)) -> V)
        }
        pub fn drain(&mut self) -> crate::vec::IntoIter<(K, V)> {
            let e = crate::mem::replace(&mut self.entries, Vec::new());
            self.hashes.clear();
            self.index.clear();
            e.into_iter()
        }
    }

    impl<K: Hash + Eq, V> HashMap<K, V> {
        fn find<Q: Hash + Eq + ?Sized>(&self, k: &Q, h: u64) -> Option<(usize, usize)> where K: Borrow<Q> {
            let n = self.index.len();
            if n == 0 { return None; }
            let mut i = (h as usize) & (n - 1);
            loop {
                let s = self.index[i];
                if s == 0 { return None; }
                if s >= 2 && self.hashes[s - 2] == h && <K as Borrow<Q>>::borrow(&self.entries[s - 2].0) == k { return Some((i, s - 2)); }
                i = (i + 1) & (n - 1);
            }
        }
        fn rebuild(&mut self, n: usize) {
            self.index = crate::vec::from_elem(0usize, n);
            let mut e = 0;
            while e < self.entries.len() {
                let mut i = (self.hashes[e] as usize) & (n - 1);
                while self.index[i] != 0 { i = (i + 1) & (n - 1); }
                self.index[i] = e + 2;
                e += 1;
            }
        }
        fn slot_for_new(&mut self, h: u64) -> usize {
            if (self.entries.len() + 1) * 2 > self.index.len() {
                let n = if self.index.len() == 0 { 8 } else { self.index.len() * 2 };
                self.rebuild(n);
            }
            let n = self.index.len();
            let mut i = (h as usize) & (n - 1);
            while self.index[i] >= 2 { i = (i + 1) & (n - 1); }
            i
        }
        pub fn insert(&mut self, k: K, v: V) -> Option<V> {
            let h = hash_of(&k);
            if let Some((_, e)) = self.find(&k, h) { return Some(crate::mem::replace(&mut self.entries[e].1, v)); }
            let s = self.slot_for_new(h);
            self.index[s] = self.entries.len() + 2;
            self.entries.push((k, v));
            self.hashes.push(h);
            None
        }
        pub fn try_insert(&mut self, k: K, v: V) -> Result<&mut V, ()> {
            if self.contains_key(&k) { return Err(()); }
            Ok(self.entry(k).or_insert(v))
        }
        pub fn get<Q: Hash + Eq + ?Sized>(&self, k: &Q) -> Option<&V> where K: Borrow<Q> {
            match self.find(k, hash_of(k)) { Some((_, e)) => Some(&self.entries[e].1), None => None }
        }
        pub fn get_mut<Q: Hash + Eq + ?Sized>(&mut self, k: &Q) -> Option<&mut V> where K: Borrow<Q> {
            match self.find(k, hash_of(k)) { Some((_, e)) => Some(&mut self.entries[e].1), None => None }
        }
        pub fn get_key_value<Q: Hash + Eq + ?Sized>(&self, k: &Q) -> Option<(&K, &V)> where K: Borrow<Q> {
            match self.find(k, hash_of(k)) { Some((_, e)) => { let p = &self.entries[e]; Some((&p.0, &p.1)) } None => None }
        }
        pub fn contains_key<Q: Hash + Eq + ?Sized>(&self, k: &Q) -> bool where K: Borrow<Q> { self.find(k, hash_of(k)).is_some() }
        pub fn remove<Q: Hash + Eq + ?Sized>(&mut self, k: &Q) -> Option<V> where K: Borrow<Q> {
            match self.remove_entry(k) { Some((_, v)) => Some(v), None => None }
        }
        pub fn remove_entry<Q: Hash + Eq + ?Sized>(&mut self, k: &Q) -> Option<(K, V)> where K: Borrow<Q> {
            let (slot, e) = self.find(k, hash_of(k))?;
            self.index[slot] = 1;
            let last = self.entries.len() - 1;
            if e != last {
                // the last entry moves to e: repoint its slot
                let n = self.index.len();
                let mut i = (self.hashes[last] as usize) & (n - 1);
                while self.index[i] != last + 2 { i = (i + 1) & (n - 1); }
                self.index[i] = e + 2;
            }
            self.hashes.swap_remove(e);
            Some(self.entries.swap_remove(e))
        }
        pub fn entry(&mut self, k: K) -> Entry<K, V> {
            let h = hash_of(&k);
            match self.find(&k, h) {
                Some((_, e)) => Entry::Occupied(OccupiedEntry { map: self, idx: e }),
                None => Entry::Vacant(VacantEntry { map: self, key: k, hash: h }),
            }
        }
        pub fn retain<F: FnMut(&K, &mut V) -> bool>(&mut self, f: F) {
            let mut f = f;
            let mut keep: Vec<bool> = Vec::new();
            for e in self.entries.iter_mut() { keep.push(f(&e.0, &mut e.1)); }
            let old = crate::mem::replace(&mut self.entries, Vec::new());
            let oldh = crate::mem::replace(&mut self.hashes, Vec::new());
            let mut i = 0;
            for e in old {
                if keep[i] { self.entries.push(e); self.hashes.push(oldh[i]); }
                i += 1;
            }
            let n = self.index.len();
            if n > 0 { self.rebuild(n); }
        }
        pub fn extract_if<F: FnMut(&K, &mut V) -> bool>(&mut self, f: F) -> crate::vec::IntoIter<(K, V)> {
            let mut f = f;
            let old = crate::mem::replace(&mut self.entries, Vec::new());
            let oldh = crate::mem::replace(&mut self.hashes, Vec::new());
            let mut out = Vec::new();
            let mut i = 0;
            for mut e in old {
                if f(&e.0, &mut e.1) { out.push(e); } else { self.entries.push(e); self.hashes.push(oldh[i]); }
                i += 1;
            }
            let n = self.index.len();
            if n > 0 { self.rebuild(n); }
            out.into_iter()
        }
    }

    pub enum Entry<'a, K, V> { Occupied(OccupiedEntry<'a, K, V>), Vacant(VacantEntry<'a, K, V>) }
    pub struct OccupiedEntry<'a, K, V> { map: &'a mut HashMap<K, V>, idx: usize }
    pub struct VacantEntry<'a, K, V> { map: &'a mut HashMap<K, V>, key: K, hash: u64 }

    impl<'a, K: Hash + Eq, V> Entry<'a, K, V> {
        pub fn or_insert(self, default: V) -> &'a mut V {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(default) }
        }
        pub fn or_insert_with<F: FnOnce() -> V>(self, default: F) -> &'a mut V {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(default()) }
        }
        pub fn or_insert_with_key<F: FnOnce(&K) -> V>(self, default: F) -> &'a mut V {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => { let x = default(&v.key); v.insert(x) } }
        }
        pub fn or_default(self) -> &'a mut V where V: Default {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(V::default()) }
        }
        pub fn and_modify<F: FnOnce(&mut V)>(self, f: F) -> Entry<'a, K, V> {
            match self {
                Entry::Occupied(o) => { f(&mut o.map.entries[o.idx].1); Entry::Occupied(o) }
                Entry::Vacant(v) => Entry::Vacant(v),
            }
        }
        pub fn key(&self) -> &K { match self { Entry::Occupied(o) => o.key(), Entry::Vacant(v) => &v.key } }
    }
    impl<'a, K: Hash + Eq, V> OccupiedEntry<'a, K, V> {
        pub fn get(&self) -> &V { &self.map.entries[self.idx].1 }
        pub fn get_mut(&mut self) -> &mut V { &mut self.map.entries[self.idx].1 }
        pub fn into_mut(self) -> &'a mut V { &mut self.map.entries[self.idx].1 }
        pub fn key(&self) -> &K { &self.map.entries[self.idx].0 }
        pub fn insert(&mut self, v: V) -> V { crate::mem::replace(&mut self.map.entries[self.idx].1, v) }
        pub fn remove(self) -> V { self.remove_entry().1 }
        pub fn remove_entry(self) -> (K, V) {
            let h = self.map.hashes[self.idx];
            let _ = h;
            let k: *const K = &self.map.entries[self.idx].0;
            self.map.remove_entry(unsafe { &*k }).unwrap()
        }
    }
    impl<'a, K: Hash + Eq, V> VacantEntry<'a, K, V> {
        pub fn insert(self, v: V) -> &'a mut V {
            let m = self.map;
            let s = m.slot_for_new(self.hash);
            m.index[s] = m.entries.len() + 2;
            m.entries.push((self.key, v));
            m.hashes.push(self.hash);
            let n = m.entries.len();
            &mut m.entries[n - 1].1
        }
        pub fn key(&self) -> &K { &self.key }
        pub fn into_key(self) -> K { self.key }
    }

    impl<K: Clone, V: Clone> Clone for HashMap<K, V> {
        fn clone(&self) -> HashMap<K, V> { HashMap { entries: self.entries.clone(), hashes: self.hashes.clone(), index: self.index.clone() } }
    }
    impl<K, V> Default for HashMap<K, V> { fn default() -> HashMap<K, V> { HashMap::new() } }
    impl<K: fmt::Debug, V: fmt::Debug> fmt::Debug for HashMap<K, V> {
        fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
            let mut m = f.debug_map();
            for e in self.entries.iter() { m.entry(&e.0, &e.1); }
            m.finish()
        }
    }
    impl<K: Hash + Eq, V: PartialEq> PartialEq for HashMap<K, V> {
        fn eq(&self, other: &HashMap<K, V>) -> bool {
            if self.len() != other.len() { return false; }
            for (k, v) in self.iter() {
                match other.get(k) { Some(w) => if *v != *w { return false; }, None => return false }
            }
            true
        }
    }
    impl<K: Hash + Eq, V: Eq> Eq for HashMap<K, V> {}
    impl<'a, K: Hash + Eq + crate::borrow::Borrow<Q>, Q: Hash + Eq + ?Sized, V> Index<&'a Q> for HashMap<K, V> {
        type Output = V;
        fn index(&self, k: &Q) -> &V { self.get(k).expect("key not found in HashMap") }
    }
    impl<K: Hash + Eq, V> FromIterator<(K, V)> for HashMap<K, V> {
        fn from_iter<I: IntoIterator<Item = (K, V)>>(iter: I) -> HashMap<K, V> {
            let mut m = HashMap::new();
            for (k, v) in iter { m.insert(k, v); }
            m
        }
    }
    impl<K: Hash + Eq, V> Extend<(K, V)> for HashMap<K, V> {
        fn extend<I: IntoIterator<Item = (K, V)>>(&mut self, iter: I) { for (k, v) in iter { self.insert(k, v); } }
    }
    impl<'b, K: Hash + Eq + Copy, V: Copy> Extend<(&'b K, &'b V)> for HashMap<K, V> {
        fn extend<I: IntoIterator<Item = (&'b K, &'b V)>>(&mut self, iter: I) { for (k, v) in iter { self.insert(*k, *v); } }
    }
    impl<K: Hash + Eq, V, const N: usize> From<[(K, V); N]> for HashMap<K, V> {
        fn from(a: [(K, V); N]) -> HashMap<K, V> { let v: Vec<(K, V)> = Vec::from(a); v.into_iter().collect() }
    }

    pub struct Iter<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Iter<'a, K, V> {
        type Item = (&'a K, &'a V);
        fn next(&mut self) -> Option<(&'a K, &'a V)> { match self.it.next() { Some(e) => Some((&e.0, &e.1)), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> ExactSizeIterator for Iter<'a, K, V> {}
    impl<'a, K, V> Clone for Iter<'a, K, V> { fn clone(&self) -> Self { Iter { it: self.it.clone() } } }
    pub struct IterMut<'a, K, V> { it: crate::slice::IterMut<'a, (K, V)> }
    impl<'a, K, V> Iterator for IterMut<'a, K, V> {
        type Item = (&'a K, &'a mut V);
        fn next(&mut self) -> Option<(&'a K, &'a mut V)> { match self.it.next() { Some(e) => Some((&e.0, &mut e.1)), None => None } }
    }
    pub struct Keys<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Keys<'a, K, V> {
        type Item = &'a K;
        fn next(&mut self) -> Option<&'a K> { match self.it.next() { Some(e) => Some(&e.0), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> ExactSizeIterator for Keys<'a, K, V> {}
    impl<'a, K, V> Clone for Keys<'a, K, V> { fn clone(&self) -> Self { Keys { it: self.it.clone() } } }
    pub struct Values<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Values<'a, K, V> {
        type Item = &'a V;
        fn next(&mut self) -> Option<&'a V> { match self.it.next() { Some(e) => Some(&e.1), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> ExactSizeIterator for Values<'a, K, V> {}
    pub struct ValuesMut<'a, K, V> { it: crate::slice::IterMut<'a, (K, V)> }
    impl<'a, K, V> Iterator for ValuesMut<'a, K, V> {
        type Item = &'a mut V;
        fn next(&mut self) -> Option<&'a mut V> { match self.it.next() { Some(e) => Some(&mut e.1), None => None } }
    }
    impl<K, V> IntoIterator for HashMap<K, V> {
        type Item = (K, V);
        type IntoIter = crate::vec::IntoIter<(K, V)>;
        fn into_iter(self) -> crate::vec::IntoIter<(K, V)> { self.entries.into_iter() }
    }
    impl<'a, K, V> IntoIterator for &'a HashMap<K, V> {
        type Item = (&'a K, &'a V);
        type IntoIter = Iter<'a, K, V>;
        fn into_iter(self) -> Iter<'a, K, V> { self.iter() }
    }
    impl<'a, K, V> IntoIterator for &'a mut HashMap<K, V> {
        type Item = (&'a K, &'a mut V);
        type IntoIter = IterMut<'a, K, V>;
        fn into_iter(self) -> IterMut<'a, K, V> { self.iter_mut() }
    }
}

pub mod hash_set {
    use crate::borrow::Borrow;
    use crate::fmt;
    use crate::hash::Hash;
    use crate::option::Option::{self, None, Some};
    use crate::vec::Vec;
    use super::hash_map::{self, HashMap};

    pub struct HashSet<T> { map: HashMap<T, ()> }
    impl<T> HashSet<T> {
        pub fn new() -> HashSet<T> { HashSet { map: HashMap::new() } }
        pub fn with_capacity(_n: usize) -> HashSet<T> { HashSet::new() }
        pub fn len(&self) -> usize { self.map.len() }
        pub fn is_empty(&self) -> bool { self.map.len() == 0 }
        pub fn clear(&mut self) { self.map.clear() }
        pub fn iter(&self) -> hash_map::Keys<T, ()> { self.map.keys() }
        pub fn drain(&mut self) -> crate::iter::Map<crate::vec::IntoIter<(T, ())>, fn((T, ())) -> T> {
            fn first<T>(e: (T, ())) -> T { e.0 }
            self.map.drain().map(first::<T> as fn((T, ())) -> T)
        }
        pub fn reserve(&mut self, _n: usize) {}
    }
    impl<T: Hash + Eq> HashSet<T> {
        pub fn insert(&mut self, v: T) -> bool { if self.map.contains_key(&v) { false } else { self.map.insert(v, ()); true } }
        pub fn replace(&mut self, v: T) -> Option<T> { let old = self.map.remove_entry(&v); self.map.insert(v, ()); match old { Some((k, _)) => Some(k), None => None } }
        pub fn contains<Q: Hash + Eq + ?Sized>(&self, v: &Q) -> bool where T: Borrow<Q> { self.map.contains_key(v) }
        pub fn get<Q: Hash + Eq + ?Sized>(&self, v: &Q) -> Option<&T> where T: Borrow<Q> {
            match self.map.get_key_value(v) { Some((k, _)) => Some(k), None => None }
        }
        pub fn remove<Q: Hash + Eq + ?Sized>(&mut self, v: &Q) -> bool where T: Borrow<Q> { self.map.remove(v).is_some() }
        pub fn take<Q: Hash + Eq + ?Sized>(&mut self, v: &Q) -> Option<T> where T: Borrow<Q> {
            match self.map.remove_entry(v) { Some((k, _)) => Some(k), None => None }
        }
        pub fn retain<F: FnMut(&T) -> bool>(&mut self, f: F) { let mut f = f; self.map.retain(|k, _| f(k)); }
        pub fn union<'a>(&'a self, other: &'a HashSet<T>) -> crate::vec::IntoIter<&'a T> {
            let mut v: Vec<&T> = self.iter().collect();
            for x in other.iter() { if !self.contains(x) { v.push(x); } }
            v.into_iter()
        }
        pub fn intersection<'a>(&'a self, other: &'a HashSet<T>) -> crate::vec::IntoIter<&'a T> {
            let v: Vec<&T> = self.iter().filter(|x| other.contains(*x)).collect();
            v.into_iter()
        }
        pub fn difference<'a>(&'a self, other: &'a HashSet<T>) -> crate::vec::IntoIter<&'a T> {
            let v: Vec<&T> = self.iter().filter(|x| !other.contains(*x)).collect();
            v.into_iter()
        }
        pub fn symmetric_difference<'a>(&'a self, other: &'a HashSet<T>) -> crate::vec::IntoIter<&'a T> {
            let mut v: Vec<&T> = self.iter().filter(|x| !other.contains(*x)).collect();
            for x in other.iter() { if !self.contains(x) { v.push(x); } }
            v.into_iter()
        }
        pub fn is_subset(&self, other: &HashSet<T>) -> bool { self.iter().all(|x| other.contains(x)) }
        pub fn is_superset(&self, other: &HashSet<T>) -> bool { other.is_subset(self) }
        pub fn is_disjoint(&self, other: &HashSet<T>) -> bool { self.iter().all(|x| !other.contains(x)) }
    }
    impl<T: Clone> Clone for HashSet<T> { fn clone(&self) -> HashSet<T> { HashSet { map: self.map.clone() } } }
    impl<T> Default for HashSet<T> { fn default() -> HashSet<T> { HashSet::new() } }
    impl<T: fmt::Debug> fmt::Debug for HashSet<T> {
        fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { let mut s = f.debug_set(); for k in self.map.keys() { s.entry(k); } s.finish() }
    }
    impl<T: Hash + Eq> PartialEq for HashSet<T> {
        fn eq(&self, other: &HashSet<T>) -> bool { self.len() == other.len() && self.is_subset(other) }
    }
    impl<T: Hash + Eq> Eq for HashSet<T> {}
    impl<T: Hash + Eq> FromIterator<T> for HashSet<T> {
        fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> HashSet<T> { let mut s = HashSet::new(); for x in iter { s.insert(x); } s }
    }
    impl<T: Hash + Eq> Extend<T> for HashSet<T> {
        fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) { for x in iter { self.insert(x); } }
    }
    impl<'b, T: Hash + Eq + Copy> Extend<&'b T> for HashSet<T> {
        fn extend<I: IntoIterator<Item = &'b T>>(&mut self, iter: I) { for x in iter { self.insert(*x); } }
    }
    impl<T: Hash + Eq, const N: usize> From<[T; N]> for HashSet<T> {
        fn from(a: [T; N]) -> HashSet<T> { let v: Vec<T> = Vec::from(a); v.into_iter().collect() }
    }
    impl<T> IntoIterator for HashSet<T> {
        type Item = T;
        type IntoIter = crate::iter::Map<crate::vec::IntoIter<(T, ())>, fn((T, ())) -> T>;
        fn into_iter(self) -> crate::iter::Map<crate::vec::IntoIter<(T, ())>, fn((T, ())) -> T> {
            fn first<T>(e: (T, ())) -> T { e.0 }
            self.map.into_iter().map(first::<T> as fn((T, ())) -> T)
        }
    }
    impl<'a, T> IntoIterator for &'a HashSet<T> {
        type Item = &'a T;
        type IntoIter = hash_map::Keys<'a, T, ()>;
        fn into_iter(self) -> hash_map::Keys<'a, T, ()> { self.map.keys() }
    }
    impl<'a, 'b, T: Hash + Eq + Clone> crate::ops::BitAnd<&'b HashSet<T>> for &'a HashSet<T> {
        type Output = HashSet<T>;
        fn bitand(self, rhs: &HashSet<T>) -> HashSet<T> { self.intersection(rhs).cloned().collect() }
    }
    impl<'a, 'b, T: Hash + Eq + Clone> crate::ops::BitOr<&'b HashSet<T>> for &'a HashSet<T> {
        type Output = HashSet<T>;
        fn bitor(self, rhs: &HashSet<T>) -> HashSet<T> { self.union(rhs).cloned().collect() }
    }
    impl<'a, 'b, T: Hash + Eq + Clone> crate::ops::Sub<&'b HashSet<T>> for &'a HashSet<T> {
        type Output = HashSet<T>;
        fn sub(self, rhs: &HashSet<T>) -> HashSet<T> { self.difference(rhs).cloned().collect() }
    }
}

pub mod btree_map {
    use crate::borrow::Borrow;
    use crate::cmp::Ordering;
    use crate::fmt;
    use crate::ops::Index;
    use crate::option::Option::{self, None, Some};
    use crate::result::Result::{Err, Ok};
    use crate::vec::Vec;

    pub struct BTreeMap<K, V> { entries: Vec<(K, V)> }

    impl<K, V> BTreeMap<K, V> {
        pub const fn new() -> BTreeMap<K, V> { BTreeMap { entries: Vec::new() } }
        pub fn len(&self) -> usize { self.entries.len() }
        pub fn is_empty(&self) -> bool { self.entries.len() == 0 }
        pub fn clear(&mut self) { self.entries.clear() }
        pub fn iter(&self) -> Iter<K, V> { Iter { it: self.entries.iter() } }
        pub fn iter_mut(&mut self) -> IterMut<K, V> { IterMut { it: self.entries.iter_mut() } }
        pub fn keys(&self) -> Keys<K, V> { Keys { it: self.entries.iter() } }
        pub fn values(&self) -> Values<K, V> { Values { it: self.entries.iter() } }
        pub fn values_mut(&mut self) -> ValuesMut<K, V> { ValuesMut { it: self.entries.iter_mut() } }
        pub fn into_keys(self) -> crate::vec::IntoIter<K> { let v: Vec<K> = self.entries.into_iter().map(|e| e.0).collect(); v.into_iter() }
        pub fn into_values(self) -> crate::vec::IntoIter<V> { let v: Vec<V> = self.entries.into_iter().map(|e| e.1).collect(); v.into_iter() }
        pub fn first_key_value(&self) -> Option<(&K, &V)> { match self.entries.first() { Some(e) => Some((&e.0, &e.1)), None => None } }
        pub fn last_key_value(&self) -> Option<(&K, &V)> { match self.entries.last() { Some(e) => Some((&e.0, &e.1)), None => None } }
        pub fn pop_first(&mut self) -> Option<(K, V)> { if self.entries.len() == 0 { None } else { Some(self.entries.remove(0)) } }
        pub fn pop_last(&mut self) -> Option<(K, V)> { self.entries.pop() }
    }
    impl<K: Ord, V> BTreeMap<K, V> {
        fn search<Q: Ord + ?Sized>(&self, k: &Q) -> Result<usize, usize> where K: Borrow<Q> {
            self.entries.binary_search_by(|e| <K as Borrow<Q>>::borrow(&e.0).cmp(k))
        }
        pub fn insert(&mut self, k: K, v: V) -> Option<V> {
            match self.search(&k) {
                Ok(i) => Some(crate::mem::replace(&mut self.entries[i].1, v)),
                Err(i) => { self.entries.insert(i, (k, v)); None }
            }
        }
        pub fn get<Q: Ord + ?Sized>(&self, k: &Q) -> Option<&V> where K: Borrow<Q> {
            match self.search(k) { Ok(i) => Some(&self.entries[i].1), Err(_) => None }
        }
        pub fn get_mut<Q: Ord + ?Sized>(&mut self, k: &Q) -> Option<&mut V> where K: Borrow<Q> {
            match self.search(k) { Ok(i) => Some(&mut self.entries[i].1), Err(_) => None }
        }
        pub fn get_key_value<Q: Ord + ?Sized>(&self, k: &Q) -> Option<(&K, &V)> where K: Borrow<Q> {
            match self.search(k) { Ok(i) => { let e = &self.entries[i]; Some((&e.0, &e.1)) } Err(_) => None }
        }
        pub fn contains_key<Q: Ord + ?Sized>(&self, k: &Q) -> bool where K: Borrow<Q> { self.search(k).is_ok() }
        pub fn remove<Q: Ord + ?Sized>(&mut self, k: &Q) -> Option<V> where K: Borrow<Q> {
            match self.search(k) { Ok(i) => Some(self.entries.remove(i).1), Err(_) => None }
        }
        pub fn remove_entry<Q: Ord + ?Sized>(&mut self, k: &Q) -> Option<(K, V)> where K: Borrow<Q> {
            match self.search(k) { Ok(i) => Some(self.entries.remove(i)), Err(_) => None }
        }
        pub fn entry(&mut self, k: K) -> Entry<K, V> {
            match self.search(&k) {
                Ok(i) => Entry::Occupied(OccupiedEntry { map: self, idx: i }),
                Err(i) => Entry::Vacant(VacantEntry { map: self, key: k, idx: i }),
            }
        }
        pub fn retain<F: FnMut(&K, &mut V) -> bool>(&mut self, f: F) {
            let mut f = f;
            self.entries.retain_mut(|e| f(&e.0, &mut e.1));
        }
        pub fn range<R: RangeArg<K>>(&self, r: R) -> Iter<K, V> {
            let mut a = 0;
            while a < self.entries.len() && !r.__after_start(&self.entries[a].0) { a += 1; }
            let mut b = a;
            while b < self.entries.len() && r.__before_end(&self.entries[b].0) { b += 1; }
            Iter { it: self.entries[a..b].iter() }
        }
        pub fn range_mut<R: RangeArg<K>>(&mut self, r: R) -> IterMut<K, V> {
            let mut a = 0;
            while a < self.entries.len() && !r.__after_start(&self.entries[a].0) { a += 1; }
            let mut b = a;
            while b < self.entries.len() && r.__before_end(&self.entries[b].0) { b += 1; }
            IterMut { it: self.entries[a..b].iter_mut() }
        }
        pub fn split_off<Q: Ord + ?Sized>(&mut self, k: &Q) -> BTreeMap<K, V> where K: Borrow<Q> {
            let i = match self.search(k) { Ok(i) => i, Err(i) => i };
            BTreeMap { entries: self.entries.split_off(i) }
        }
        pub fn append(&mut self, other: &mut BTreeMap<K, V>) {
            let o = crate::mem::replace(&mut other.entries, Vec::new());
            for (k, v) in o { self.insert(k, v); }
        }
        pub fn first_entry(&mut self) -> Option<OccupiedEntry<K, V>> {
            if self.entries.len() == 0 { None } else { Some(OccupiedEntry { map: self, idx: 0 }) }
        }
        pub fn last_entry(&mut self) -> Option<OccupiedEntry<K, V>> {
            let n = self.entries.len();
            if n == 0 { None } else { Some(OccupiedEntry { map: self, idx: n - 1 }) }
        }
    }

    // ranges over keys: a..b, a..=b, a.., ..b, ..=b, ..
    pub trait RangeArg<K> { fn __after_start(&self, k: &K) -> bool; fn __before_end(&self, k: &K) -> bool; }
    impl<K: Ord> RangeArg<K> for crate::ops::Range<K> {
        fn __after_start(&self, k: &K) -> bool { *k >= self.start }
        fn __before_end(&self, k: &K) -> bool { *k < self.end }
    }
    impl<K: Ord> RangeArg<K> for crate::ops::RangeInclusive<K> {
        fn __after_start(&self, k: &K) -> bool { *k >= self.start }
        fn __before_end(&self, k: &K) -> bool { *k <= self.end }
    }
    impl<K: Ord> RangeArg<K> for crate::ops::RangeFrom<K> {
        fn __after_start(&self, k: &K) -> bool { *k >= self.start }
        fn __before_end(&self, _k: &K) -> bool { true }
    }
    impl<K: Ord> RangeArg<K> for crate::ops::RangeTo<K> {
        fn __after_start(&self, _k: &K) -> bool { true }
        fn __before_end(&self, k: &K) -> bool { *k < self.end }
    }
    impl<K: Ord> RangeArg<K> for crate::ops::RangeToInclusive<K> {
        fn __after_start(&self, _k: &K) -> bool { true }
        fn __before_end(&self, k: &K) -> bool { *k <= self.end }
    }
    impl<K: Ord> RangeArg<K> for crate::ops::RangeFull {
        fn __after_start(&self, _k: &K) -> bool { true }
        fn __before_end(&self, _k: &K) -> bool { true }
    }

    pub enum Entry<'a, K, V> { Occupied(OccupiedEntry<'a, K, V>), Vacant(VacantEntry<'a, K, V>) }
    pub struct OccupiedEntry<'a, K, V> { map: &'a mut BTreeMap<K, V>, idx: usize }
    pub struct VacantEntry<'a, K, V> { map: &'a mut BTreeMap<K, V>, key: K, idx: usize }
    impl<'a, K: Ord, V> Entry<'a, K, V> {
        pub fn or_insert(self, default: V) -> &'a mut V {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(default) }
        }
        pub fn or_insert_with<F: FnOnce() -> V>(self, default: F) -> &'a mut V {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(default()) }
        }
        pub fn or_default(self) -> &'a mut V where V: Default {
            match self { Entry::Occupied(o) => o.into_mut(), Entry::Vacant(v) => v.insert(V::default()) }
        }
        pub fn and_modify<F: FnOnce(&mut V)>(self, f: F) -> Entry<'a, K, V> {
            match self {
                Entry::Occupied(o) => { f(&mut o.map.entries[o.idx].1); Entry::Occupied(o) }
                Entry::Vacant(v) => Entry::Vacant(v),
            }
        }
        pub fn key(&self) -> &K { match self { Entry::Occupied(o) => &o.map.entries[o.idx].0, Entry::Vacant(v) => &v.key } }
    }
    impl<'a, K: Ord, V> OccupiedEntry<'a, K, V> {
        pub fn get(&self) -> &V { &self.map.entries[self.idx].1 }
        pub fn get_mut(&mut self) -> &mut V { &mut self.map.entries[self.idx].1 }
        pub fn into_mut(self) -> &'a mut V { &mut self.map.entries[self.idx].1 }
        pub fn key(&self) -> &K { &self.map.entries[self.idx].0 }
        pub fn insert(&mut self, v: V) -> V { crate::mem::replace(&mut self.map.entries[self.idx].1, v) }
        pub fn remove(self) -> V { self.map.entries.remove(self.idx).1 }
        pub fn remove_entry(self) -> (K, V) { self.map.entries.remove(self.idx) }
    }
    impl<'a, K: Ord, V> VacantEntry<'a, K, V> {
        pub fn insert(self, v: V) -> &'a mut V {
            let m = self.map;
            m.entries.insert(self.idx, (self.key, v));
            &mut m.entries[self.idx].1
        }
        pub fn key(&self) -> &K { &self.key }
    }

    impl<K: Clone, V: Clone> Clone for BTreeMap<K, V> { fn clone(&self) -> BTreeMap<K, V> { BTreeMap { entries: self.entries.clone() } } }
    impl<K, V> Default for BTreeMap<K, V> { fn default() -> BTreeMap<K, V> { BTreeMap::new() } }
    impl<K: fmt::Debug, V: fmt::Debug> fmt::Debug for BTreeMap<K, V> {
        fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
            let mut m = f.debug_map();
            for e in self.entries.iter() { m.entry(&e.0, &e.1); }
            m.finish()
        }
    }
    impl<K: PartialEq, V: PartialEq> PartialEq for BTreeMap<K, V> { fn eq(&self, other: &BTreeMap<K, V>) -> bool { self.entries == other.entries } }
    impl<K: Eq, V: Eq> Eq for BTreeMap<K, V> {}
    impl<K: PartialOrd, V: PartialOrd> PartialOrd for BTreeMap<K, V> {
        fn partial_cmp(&self, other: &BTreeMap<K, V>) -> Option<Ordering> { self.entries.partial_cmp(&other.entries) }
    }
    impl<K: Ord, V: Ord> Ord for BTreeMap<K, V> { fn cmp(&self, other: &BTreeMap<K, V>) -> Ordering { self.entries.cmp(&other.entries) } }
    impl<K: crate::hash::Hash, V: crate::hash::Hash> crate::hash::Hash for BTreeMap<K, V> {
        fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { self.entries.hash(state) }
    }
    impl<'a, K: Ord + Borrow<Q>, Q: Ord + ?Sized, V> Index<&'a Q> for BTreeMap<K, V> {
        type Output = V;
        fn index(&self, k: &Q) -> &V { self.get(k).expect("no entry found for key") }
    }
    impl<K: Ord, V> FromIterator<(K, V)> for BTreeMap<K, V> {
        fn from_iter<I: IntoIterator<Item = (K, V)>>(iter: I) -> BTreeMap<K, V> {
            let mut m = BTreeMap::new();
            for (k, v) in iter { m.insert(k, v); }
            m
        }
    }
    impl<K: Ord, V> Extend<(K, V)> for BTreeMap<K, V> {
        fn extend<I: IntoIterator<Item = (K, V)>>(&mut self, iter: I) { for (k, v) in iter { self.insert(k, v); } }
    }
    impl<K: Ord, V, const N: usize> From<[(K, V); N]> for BTreeMap<K, V> {
        fn from(a: [(K, V); N]) -> BTreeMap<K, V> { let v: Vec<(K, V)> = Vec::from(a); v.into_iter().collect() }
    }

    pub struct Iter<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Iter<'a, K, V> {
        type Item = (&'a K, &'a V);
        fn next(&mut self) -> Option<(&'a K, &'a V)> { match self.it.next() { Some(e) => Some((&e.0, &e.1)), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> DoubleEndedIterator for Iter<'a, K, V> {
        fn next_back(&mut self) -> Option<(&'a K, &'a V)> { match self.it.next_back() { Some(e) => Some((&e.0, &e.1)), None => None } }
    }
    impl<'a, K, V> ExactSizeIterator for Iter<'a, K, V> {}
    pub struct IterMut<'a, K, V> { it: crate::slice::IterMut<'a, (K, V)> }
    impl<'a, K, V> Iterator for IterMut<'a, K, V> {
        type Item = (&'a K, &'a mut V);
        fn next(&mut self) -> Option<(&'a K, &'a mut V)> { match self.it.next() { Some(e) => Some((&e.0, &mut e.1)), None => None } }
    }
    impl<'a, K, V> DoubleEndedIterator for IterMut<'a, K, V> {
        fn next_back(&mut self) -> Option<(&'a K, &'a mut V)> { match self.it.next_back() { Some(e) => Some((&e.0, &mut e.1)), None => None } }
    }
    pub struct Keys<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Keys<'a, K, V> {
        type Item = &'a K;
        fn next(&mut self) -> Option<&'a K> { match self.it.next() { Some(e) => Some(&e.0), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> DoubleEndedIterator for Keys<'a, K, V> {
        fn next_back(&mut self) -> Option<&'a K> { match self.it.next_back() { Some(e) => Some(&e.0), None => None } }
    }
    impl<'a, K, V> ExactSizeIterator for Keys<'a, K, V> {}
    pub struct Values<'a, K, V> { it: crate::slice::Iter<'a, (K, V)> }
    impl<'a, K, V> Iterator for Values<'a, K, V> {
        type Item = &'a V;
        fn next(&mut self) -> Option<&'a V> { match self.it.next() { Some(e) => Some(&e.1), None => None } }
        fn size_hint(&self) -> (usize, Option<usize>) { self.it.size_hint() }
    }
    impl<'a, K, V> DoubleEndedIterator for Values<'a, K, V> {
        fn next_back(&mut self) -> Option<&'a V> { match self.it.next_back() { Some(e) => Some(&e.1), None => None } }
    }
    impl<'a, K, V> ExactSizeIterator for Values<'a, K, V> {}
    pub struct ValuesMut<'a, K, V> { it: crate::slice::IterMut<'a, (K, V)> }
    impl<'a, K, V> Iterator for ValuesMut<'a, K, V> {
        type Item = &'a mut V;
        fn next(&mut self) -> Option<&'a mut V> { match self.it.next() { Some(e) => Some(&mut e.1), None => None } }
    }
    impl<K, V> IntoIterator for BTreeMap<K, V> {
        type Item = (K, V);
        type IntoIter = crate::vec::IntoIter<(K, V)>;
        fn into_iter(self) -> crate::vec::IntoIter<(K, V)> { self.entries.into_iter() }
    }
    impl<'a, K, V> IntoIterator for &'a BTreeMap<K, V> {
        type Item = (&'a K, &'a V);
        type IntoIter = Iter<'a, K, V>;
        fn into_iter(self) -> Iter<'a, K, V> { self.iter() }
    }
    impl<'a, K, V> IntoIterator for &'a mut BTreeMap<K, V> {
        type Item = (&'a K, &'a mut V);
        type IntoIter = IterMut<'a, K, V>;
        fn into_iter(self) -> IterMut<'a, K, V> { self.iter_mut() }
    }
}

pub mod btree_set {
    use crate::borrow::Borrow;
    use crate::cmp::Ordering;
    use crate::fmt;
    use crate::option::Option::{self, None, Some};
    use crate::vec::Vec;
    use super::btree_map::{self, BTreeMap};

    pub struct BTreeSet<T> { map: BTreeMap<T, ()> }
    impl<T> BTreeSet<T> {
        pub const fn new() -> BTreeSet<T> { BTreeSet { map: BTreeMap::new() } }
        pub fn len(&self) -> usize { self.map.len() }
        pub fn is_empty(&self) -> bool { self.map.len() == 0 }
        pub fn clear(&mut self) { self.map.clear() }
        pub fn iter(&self) -> btree_map::Keys<T, ()> { self.map.keys() }
        pub fn first(&self) -> Option<&T> { match self.map.first_key_value() { Some((k, _)) => Some(k), None => None } }
        pub fn last(&self) -> Option<&T> { match self.map.last_key_value() { Some((k, _)) => Some(k), None => None } }
        pub fn pop_first(&mut self) -> Option<T> { match self.map.pop_first() { Some((k, _)) => Some(k), None => None } }
        pub fn pop_last(&mut self) -> Option<T> { match self.map.pop_last() { Some((k, _)) => Some(k), None => None } }
    }
    impl<T: Ord> BTreeSet<T> {
        pub fn insert(&mut self, v: T) -> bool { if self.map.contains_key(&v) { false } else { self.map.insert(v, ()); true } }
        pub fn contains<Q: Ord + ?Sized>(&self, v: &Q) -> bool where T: Borrow<Q> { self.map.contains_key(v) }
        pub fn get<Q: Ord + ?Sized>(&self, v: &Q) -> Option<&T> where T: Borrow<Q> {
            match self.map.get_key_value(v) { Some((k, _)) => Some(k), None => None }
        }
        pub fn remove<Q: Ord + ?Sized>(&mut self, v: &Q) -> bool where T: Borrow<Q> { self.map.remove(v).is_some() }
        pub fn take<Q: Ord + ?Sized>(&mut self, v: &Q) -> Option<T> where T: Borrow<Q> {
            match self.map.remove_entry(v) { Some((k, _)) => Some(k), None => None }
        }
        pub fn retain<F: FnMut(&T) -> bool>(&mut self, f: F) { let mut f = f; self.map.retain(|k, _| f(k)); }
        pub fn range<R: btree_map::RangeArg<T>>(&self, r: R) -> crate::vec::IntoIter<&T> {
            let v: Vec<&T> = self.map.range(r).map(|(k, _)| k).collect();
            v.into_iter()
        }
        pub fn union<'a>(&'a self, other: &'a BTreeSet<T>) -> crate::vec::IntoIter<&'a T> {
            let mut v: Vec<&T> = self.iter().collect();
            for x in other.iter() { if !self.contains(x) { v.push(x); } }
            v.sort();
            v.into_iter()
        }
        pub fn intersection<'a>(&'a self, other: &'a BTreeSet<T>) -> crate::vec::IntoIter<&'a T> {
            let v: Vec<&T> = self.iter().filter(|x| other.contains(*x)).collect();
            v.into_iter()
        }
        pub fn difference<'a>(&'a self, other: &'a BTreeSet<T>) -> crate::vec::IntoIter<&'a T> {
            let v: Vec<&T> = self.iter().filter(|x| !other.contains(*x)).collect();
            v.into_iter()
        }
        pub fn symmetric_difference<'a>(&'a self, other: &'a BTreeSet<T>) -> crate::vec::IntoIter<&'a T> {
            let mut v: Vec<&T> = self.iter().filter(|x| !other.contains(*x)).collect();
            for x in other.iter() { if !self.contains(x) { v.push(x); } }
            v.sort();
            v.into_iter()
        }
        pub fn is_subset(&self, other: &BTreeSet<T>) -> bool { self.iter().all(|x| other.contains(x)) }
        pub fn is_superset(&self, other: &BTreeSet<T>) -> bool { other.is_subset(self) }
        pub fn is_disjoint(&self, other: &BTreeSet<T>) -> bool { self.iter().all(|x| !other.contains(x)) }
        pub fn append(&mut self, other: &mut BTreeSet<T>) { self.map.append(&mut other.map) }
        pub fn split_off<Q: Ord + ?Sized>(&mut self, k: &Q) -> BTreeSet<T> where T: Borrow<Q> { BTreeSet { map: self.map.split_off(k) } }
    }
    impl<T: Clone> Clone for BTreeSet<T> { fn clone(&self) -> BTreeSet<T> { BTreeSet { map: self.map.clone() } } }
    impl<T> Default for BTreeSet<T> { fn default() -> BTreeSet<T> { BTreeSet::new() } }
    impl<T: fmt::Debug> fmt::Debug for BTreeSet<T> {
        fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { let mut s = f.debug_set(); for k in self.map.keys() { s.entry(k); } s.finish() }
    }
    impl<T: PartialEq> PartialEq for BTreeSet<T> { fn eq(&self, other: &BTreeSet<T>) -> bool { self.map == other.map } }
    impl<T: Eq> Eq for BTreeSet<T> {}
    impl<T: PartialOrd> PartialOrd for BTreeSet<T> { fn partial_cmp(&self, other: &BTreeSet<T>) -> Option<Ordering> { self.map.partial_cmp(&other.map) } }
    impl<T: Ord> Ord for BTreeSet<T> { fn cmp(&self, other: &BTreeSet<T>) -> Ordering { self.map.cmp(&other.map) } }
    impl<T: crate::hash::Hash> crate::hash::Hash for BTreeSet<T> { fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { self.map.hash(state) } }
    impl<T: Ord> FromIterator<T> for BTreeSet<T> {
        fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> BTreeSet<T> { let mut s = BTreeSet::new(); for x in iter { s.insert(x); } s }
    }
    impl<T: Ord> Extend<T> for BTreeSet<T> {
        fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) { for x in iter { self.insert(x); } }
    }
    impl<T: Ord, const N: usize> From<[T; N]> for BTreeSet<T> {
        fn from(a: [T; N]) -> BTreeSet<T> { let v: Vec<T> = Vec::from(a); v.into_iter().collect() }
    }
    impl<T> IntoIterator for BTreeSet<T> {
        type Item = T;
        type IntoIter = crate::vec::IntoIter<T>;
        fn into_iter(self) -> crate::vec::IntoIter<T> { self.map.into_keys() }
    }
    impl<'a, T> IntoIterator for &'a BTreeSet<T> {
        type Item = &'a T;
        type IntoIter = btree_map::Keys<'a, T, ()>;
        fn into_iter(self) -> btree_map::Keys<'a, T, ()> { self.map.keys() }
    }
}

pub mod vec_deque {
    use crate::fmt;
    use crate::ops::{Index, IndexMut};
    use crate::option::Option::{self, None, Some};
    use crate::vec::Vec;

    // a ring buffer
    pub struct VecDeque<T> { buf: Vec<T>, head: usize, len: usize }

    impl<T> VecDeque<T> {
        pub fn new() -> VecDeque<T> { VecDeque { buf: Vec::new(), head: 0, len: 0 } }
        pub fn with_capacity(n: usize) -> VecDeque<T> { let mut d = VecDeque::new(); d.grow(n); d }
        pub fn len(&self) -> usize { self.len }
        pub fn is_empty(&self) -> bool { self.len == 0 }
        pub fn capacity(&self) -> usize { self.buf.capacity() }
        fn cap(&self) -> usize { self.buf.capacity() }
        fn slot(&self, i: usize) -> *mut T {
            let c = self.cap();
            let mut k = self.head + i;
            if k >= c { k -= c; }
            unsafe { (self.buf.as_ptr() as *mut T).add(k) }
        }
        fn grow(&mut self, want: usize) {
            let old = self.cap();
            if want <= old { return; }
            let mut nc = if old == 0 { 4 } else { old * 2 };
            if nc < want { nc = want; }
            let mut nb: Vec<T> = Vec::with_capacity(nc);
            let mut i = 0;
            while i < self.len {
                unsafe { crate::ptr::copy_nonoverlapping(self.slot(i) as *const T, nb.as_mut_ptr().add(i), 1); }
                i += 1;
            }
            self.buf = nb;
            self.head = 0;
        }
        pub fn reserve(&mut self, n: usize) { self.grow(self.len + n); }
        pub fn push_back(&mut self, v: T) {
            if self.len == self.cap() { self.grow(self.len + 1); }
            unsafe { crate::ptr::write(self.slot(self.len), v); }
            self.len += 1;
        }
        pub fn push_front(&mut self, v: T) {
            if self.len == self.cap() { self.grow(self.len + 1); }
            self.head = if self.head == 0 { self.cap() - 1 } else { self.head - 1 };
            unsafe { crate::ptr::write(self.slot(0), v); }
            self.len += 1;
        }
        pub fn pop_front(&mut self) -> Option<T> {
            if self.len == 0 { return None; }
            let v = unsafe { crate::ptr::read(self.slot(0) as *const T) };
            self.head += 1;
            if self.head == self.cap() { self.head = 0; }
            self.len -= 1;
            Some(v)
        }
        pub fn pop_back(&mut self) -> Option<T> {
            if self.len == 0 { return None; }
            self.len -= 1;
            Some(unsafe { crate::ptr::read(self.slot(self.len) as *const T) })
        }
        pub fn front(&self) -> Option<&T> { if self.len == 0 { None } else { Some(unsafe { &*self.slot(0) }) } }
        pub fn back(&self) -> Option<&T> { if self.len == 0 { None } else { Some(unsafe { &*self.slot(self.len - 1) }) } }
        pub fn front_mut(&mut self) -> Option<&mut T> { if self.len == 0 { None } else { Some(unsafe { &mut *self.slot(0) }) } }
        pub fn back_mut(&mut self) -> Option<&mut T> { if self.len == 0 { None } else { Some(unsafe { &mut *self.slot(self.len - 1) }) } }
        pub fn get(&self, i: usize) -> Option<&T> { if i < self.len { Some(unsafe { &*self.slot(i) }) } else { None } }
        pub fn get_mut(&mut self, i: usize) -> Option<&mut T> { if i < self.len { Some(unsafe { &mut *self.slot(i) }) } else { None } }
        pub fn clear(&mut self) { self.len = 0; self.head = 0; }
        pub fn iter(&self) -> Iter<T> { Iter { d: self, i: 0, j: self.len } }
        pub fn iter_mut(&mut self) -> IterMut<T> { let n = self.len; IterMut { d: self, i: 0, j: n } }
        pub fn swap(&mut self, a: usize, b: usize) {
            if a >= self.len || b >= self.len { crate::panicking::panic_str("assertion failed: i < self.len()"); }
            unsafe { crate::ptr::swap(self.slot(a), self.slot(b)); }
        }
        pub fn make_contiguous(&mut self) -> &mut [T] {
            if self.head + self.len > self.cap() {
                let c = self.cap();
                self.grow(c + 1);
            }
            unsafe { crate::slice::from_raw_parts_mut(self.slot(0), self.len) }
        }
        pub fn as_slices(&self) -> (&[T], &[T]) {
            let c = self.cap();
            if self.head + self.len <= c {
                (unsafe { crate::slice::from_raw_parts(self.slot(0) as *const T, self.len) }, &[])
            } else {
                let first = c - self.head;
                unsafe { (crate::slice::from_raw_parts(self.slot(0) as *const T, first), crate::slice::from_raw_parts(self.buf.as_ptr(), self.len - first)) }
            }
        }
        pub fn insert(&mut self, index: usize, v: T) {
            if index > self.len { crate::panicking::panic_str("index out of bounds"); }
            self.push_back(v);
            let mut i = self.len - 1;
            while i > index { self.swap(i, i - 1); i -= 1; }
        }
        pub fn remove(&mut self, index: usize) -> Option<T> {
            if index >= self.len { return None; }
            let mut i = index;
            while i + 1 < self.len { self.swap(i, i + 1); i += 1; }
            self.pop_back()
        }
        pub fn truncate(&mut self, n: usize) { if n < self.len { self.len = n; } }
        pub fn retain<F: FnMut(&T) -> bool>(&mut self, f: F) {
            let mut f = f;
            let n = self.len;
            let mut i = 0;
            while i < n {
                let v = self.pop_front().unwrap();
                if f(&v) { self.push_back(v); }
                i += 1;
            }
        }
        pub fn rotate_left(&mut self, n: usize) { let mut i = 0; while i < n { let v = self.pop_front().unwrap(); self.push_back(v); i += 1; } }
        pub fn rotate_right(&mut self, n: usize) { let mut i = 0; while i < n { let v = self.pop_back().unwrap(); self.push_front(v); i += 1; } }
        pub fn drain<R: crate::ops::RangeBounds<usize>>(&mut self, r: R) -> crate::vec::IntoIter<T> {
            let (a, b) = r.__bounds(self.len);
            let mut all: Vec<T> = Vec::new();
            while let Some(x) = self.pop_front() { all.push(x); }
            let mut out = Vec::new();
            let mut i = 0;
            for x in all { if i >= a && i < b { out.push(x); } else { self.push_back(x); } i += 1; }
            out.into_iter()
        }
        pub fn extend_from_slice(&mut self, s: &[T]) where T: Clone { for x in s { self.push_back(x.clone()); } }
        pub fn contains(&self, x: &T) -> bool where T: PartialEq { self.iter().any(|y| *y == *x) }
        pub fn append(&mut self, other: &mut VecDeque<T>) { while let Some(x) = other.pop_front() { self.push_back(x); } }
        pub fn split_off(&mut self, at: usize) -> VecDeque<T> {
            let mut out = VecDeque::new();
            while self.len > at { out.push_front(self.pop_back().unwrap()); }
            out
        }
        pub fn resize(&mut self, n: usize, v: T) where T: Clone { while self.len > n { self.pop_back(); } while self.len < n { self.push_back(v.clone()); } }
        pub fn range<R: crate::ops::RangeBounds<usize>>(&self, r: R) -> Iter<T> { let (a, b) = r.__bounds(self.len); Iter { d: self, i: a, j: b } }
        pub fn binary_search(&self, x: &T) -> Result<usize, usize> where T: Ord {
            let mut lo = 0;
            let mut hi = self.len;
            while lo < hi {
                let mid = (lo + hi) / 2;
                match self[mid].cmp(x) { crate::cmp::Ordering::Less => lo = mid + 1, crate::cmp::Ordering::Greater => hi = mid, crate::cmp::Ordering::Equal => return Ok(mid) }
            }
            Err(lo)
        }
    }
    impl<T> Index<usize> for VecDeque<T> {
        type Output = T;
        fn index(&self, i: usize) -> &T { match self.get(i) { Some(x) => x, None => crate::panicking::panic_str("Out of bounds access") } }
    }
    impl<T> IndexMut<usize> for VecDeque<T> {
        fn index_mut(&mut self, i: usize) -> &mut T { match self.get_mut(i) { Some(x) => x, None => crate::panicking::panic_str("Out of bounds access") } }
    }
    impl<T: Clone> Clone for VecDeque<T> { fn clone(&self) -> VecDeque<T> { self.iter().cloned().collect() } }
    impl<T> Default for VecDeque<T> { fn default() -> VecDeque<T> { VecDeque::new() } }
    impl<T: fmt::Debug> fmt::Debug for VecDeque<T> {
        fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { let mut l = f.debug_list(); for x in self.iter() { l.entry(x); } l.finish() }
    }
    impl<T: PartialEq> PartialEq for VecDeque<T> {
        fn eq(&self, other: &VecDeque<T>) -> bool { self.len == other.len && self.iter().zip(other.iter()).all(|(a, b)| *a == *b) }
    }
    impl<T: Eq> Eq for VecDeque<T> {}
    impl<T> FromIterator<T> for VecDeque<T> {
        fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> VecDeque<T> { let mut d = VecDeque::new(); for x in iter { d.push_back(x); } d }
    }
    impl<T> Extend<T> for VecDeque<T> { fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) { for x in iter { self.push_back(x); } } }
    impl<T> From<Vec<T>> for VecDeque<T> { fn from(v: Vec<T>) -> VecDeque<T> { v.into_iter().collect() } }
    impl<T, const N: usize> From<[T; N]> for VecDeque<T> { fn from(a: [T; N]) -> VecDeque<T> { let v: Vec<T> = Vec::from(a); v.into_iter().collect() } }

    pub struct Iter<'a, T> { d: &'a VecDeque<T>, i: usize, j: usize }
    impl<'a, T> Iterator for Iter<'a, T> {
        type Item = &'a T;
        fn next(&mut self) -> Option<&'a T> { if self.i < self.j { let r = unsafe { &*self.d.slot(self.i) }; self.i += 1; Some(r) } else { None } }
        fn size_hint(&self) -> (usize, Option<usize>) { (self.j - self.i, Some(self.j - self.i)) }
    }
    impl<'a, T> DoubleEndedIterator for Iter<'a, T> {
        fn next_back(&mut self) -> Option<&'a T> { if self.i < self.j { self.j -= 1; Some(unsafe { &*self.d.slot(self.j) }) } else { None } }
    }
    impl<'a, T> ExactSizeIterator for Iter<'a, T> {}
    pub struct IterMut<'a, T> { d: &'a mut VecDeque<T>, i: usize, j: usize }
    impl<'a, T> Iterator for IterMut<'a, T> {
        type Item = &'a mut T;
        fn next(&mut self) -> Option<&'a mut T> { if self.i < self.j { let r = unsafe { &mut *self.d.slot(self.i) }; self.i += 1; Some(r) } else { None } }
    }
    impl<'a, T> DoubleEndedIterator for IterMut<'a, T> {
        fn next_back(&mut self) -> Option<&'a mut T> { if self.i < self.j { self.j -= 1; Some(unsafe { &mut *self.d.slot(self.j) }) } else { None } }
    }
    pub struct IntoIter<T> { d: VecDeque<T> }
    impl<T> Iterator for IntoIter<T> { type Item = T; fn next(&mut self) -> Option<T> { self.d.pop_front() } }
    impl<T> DoubleEndedIterator for IntoIter<T> { fn next_back(&mut self) -> Option<T> { self.d.pop_back() } }
    impl<T> IntoIterator for VecDeque<T> { type Item = T; type IntoIter = IntoIter<T>; fn into_iter(self) -> IntoIter<T> { IntoIter { d: self } } }
    impl<'a, T> IntoIterator for &'a VecDeque<T> { type Item = &'a T; type IntoIter = Iter<'a, T>; fn into_iter(self) -> Iter<'a, T> { self.iter() } }
    impl<'a, T> IntoIterator for &'a mut VecDeque<T> { type Item = &'a mut T; type IntoIter = IterMut<'a, T>; fn into_iter(self) -> IterMut<'a, T> { self.iter_mut() } }
}

pub mod binary_heap {
    use crate::fmt;
    use crate::option::Option::{self, None, Some};
    use crate::vec::Vec;

    // a max-heap
    pub struct BinaryHeap<T> { data: Vec<T> }
    impl<T: Ord> BinaryHeap<T> {
        pub fn new() -> BinaryHeap<T> { BinaryHeap { data: Vec::new() } }
        pub fn with_capacity(n: usize) -> BinaryHeap<T> { BinaryHeap { data: Vec::with_capacity(n) } }
        pub fn push(&mut self, v: T) {
            self.data.push(v);
            let mut i = self.data.len() - 1;
            while i > 0 {
                let p = (i - 1) / 2;
                if self.data[i] <= self.data[p] { break; }
                self.data.swap(i, p);
                i = p;
            }
        }
        pub fn pop(&mut self) -> Option<T> {
            let n = self.data.len();
            if n == 0 { return None; }
            self.data.swap(0, n - 1);
            let top = self.data.pop();
            let n = self.data.len();
            let mut i = 0;
            loop {
                let l = 2 * i + 1;
                let r = l + 1;
                let mut m = i;
                if l < n && self.data[l] > self.data[m] { m = l; }
                if r < n && self.data[r] > self.data[m] { m = r; }
                if m == i { break; }
                self.data.swap(i, m);
                i = m;
            }
            top
        }
        pub fn into_sorted_vec(self) -> Vec<T> { let mut v = self.data; v.sort(); v }
    }
    impl<T> BinaryHeap<T> {
        pub fn peek(&self) -> Option<&T> { self.data.first() }
        pub fn len(&self) -> usize { self.data.len() }
        pub fn is_empty(&self) -> bool { self.data.len() == 0 }
        pub fn clear(&mut self) { self.data.clear() }
        pub fn iter(&self) -> crate::slice::Iter<T> { self.data.iter() }
        pub fn into_vec(self) -> Vec<T> { self.data }
        pub fn drain(&mut self) -> crate::vec::IntoIter<T> { crate::mem::replace(&mut self.data, Vec::new()).into_iter() }
        pub fn as_slice(&self) -> &[T] { self.data.as_slice() }
    }
    impl<T: Clone> Clone for BinaryHeap<T> { fn clone(&self) -> BinaryHeap<T> { BinaryHeap { data: self.data.clone() } } }
    impl<T: Ord> Default for BinaryHeap<T> { fn default() -> BinaryHeap<T> { BinaryHeap::new() } }
    impl<T: fmt::Debug> fmt::Debug for BinaryHeap<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(&self.data, f) } }
    impl<T: Ord> FromIterator<T> for BinaryHeap<T> {
        fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> BinaryHeap<T> { let mut h = BinaryHeap::new(); for x in iter { h.push(x); } h }
    }
    impl<T: Ord> Extend<T> for BinaryHeap<T> { fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) { for x in iter { self.push(x); } } }
    impl<T: Ord> From<Vec<T>> for BinaryHeap<T> { fn from(v: Vec<T>) -> BinaryHeap<T> { v.into_iter().collect() } }
    impl<T: Ord, const N: usize> From<[T; N]> for BinaryHeap<T> { fn from(a: [T; N]) -> BinaryHeap<T> { let v: Vec<T> = Vec::from(a); v.into_iter().collect() } }
    impl<T> IntoIterator for BinaryHeap<T> { type Item = T; type IntoIter = crate::vec::IntoIter<T>; fn into_iter(self) -> crate::vec::IntoIter<T> { self.data.into_iter() } }
    impl<'a, T> IntoIterator for &'a BinaryHeap<T> { type Item = &'a T; type IntoIter = crate::slice::Iter<'a, T>; fn into_iter(self) -> crate::slice::Iter<'a, T> { self.data.iter() } }
}

pub mod linked_list {
    use crate::fmt;
    use crate::option::Option::{self, None, Some};
    use super::vec_deque::{self, VecDeque};

    // a VecDeque underneath: same behaviour, no node pointers
    pub struct LinkedList<T> { d: VecDeque<T> }
    impl<T> LinkedList<T> {
        pub fn new() -> LinkedList<T> { LinkedList { d: VecDeque::new() } }
        pub fn len(&self) -> usize { self.d.len() }
        pub fn is_empty(&self) -> bool { self.d.is_empty() }
        pub fn clear(&mut self) { self.d.clear() }
        pub fn push_back(&mut self, v: T) { self.d.push_back(v) }
        pub fn push_front(&mut self, v: T) { self.d.push_front(v) }
        pub fn pop_back(&mut self) -> Option<T> { self.d.pop_back() }
        pub fn pop_front(&mut self) -> Option<T> { self.d.pop_front() }
        pub fn front(&self) -> Option<&T> { self.d.front() }
        pub fn back(&self) -> Option<&T> { self.d.back() }
        pub fn front_mut(&mut self) -> Option<&mut T> { self.d.front_mut() }
        pub fn back_mut(&mut self) -> Option<&mut T> { self.d.back_mut() }
        pub fn iter(&self) -> vec_deque::Iter<T> { self.d.iter() }
        pub fn iter_mut(&mut self) -> vec_deque::IterMut<T> { self.d.iter_mut() }
        pub fn append(&mut self, other: &mut LinkedList<T>) { self.d.append(&mut other.d) }
        pub fn contains(&self, x: &T) -> bool where T: PartialEq { self.d.contains(x) }
        pub fn split_off(&mut self, at: usize) -> LinkedList<T> { LinkedList { d: self.d.split_off(at) } }
    }
    impl<T: Clone> Clone for LinkedList<T> { fn clone(&self) -> LinkedList<T> { LinkedList { d: self.d.clone() } } }
    impl<T> Default for LinkedList<T> { fn default() -> LinkedList<T> { LinkedList::new() } }
    impl<T: fmt::Debug> fmt::Debug for LinkedList<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(&self.d, f) } }
    impl<T: PartialEq> PartialEq for LinkedList<T> { fn eq(&self, other: &LinkedList<T>) -> bool { self.d == other.d } }
    impl<T> FromIterator<T> for LinkedList<T> { fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> LinkedList<T> { LinkedList { d: iter.into_iter().collect() } } }
    impl<T> Extend<T> for LinkedList<T> { fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) { self.d.extend(iter) } }
    impl<T> IntoIterator for LinkedList<T> { type Item = T; type IntoIter = vec_deque::IntoIter<T>; fn into_iter(self) -> vec_deque::IntoIter<T> { self.d.into_iter() } }
    impl<'a, T> IntoIterator for &'a LinkedList<T> { type Item = &'a T; type IntoIter = vec_deque::Iter<'a, T>; fn into_iter(self) -> vec_deque::Iter<'a, T> { self.d.iter() } }
}
