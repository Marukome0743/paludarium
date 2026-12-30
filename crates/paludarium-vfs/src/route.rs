//! A path with where its walk starts, and the file system for such paths.
use std::fmt;
use std::ops::Deref;
use std::sync::Arc;

use paludarium_host::{DirectoryEntry, FileHandle, FileStat, FsStats, Xattrs};
use paludarium_types::Errno;

use crate::{FileSystem, HeldMount, MountNumber, MountPin, MountPoint, ReadOnly};

/// Where the walk of a [`Route`]'s path starts.
#[derive(Clone)]
enum Start {
    /// At the machine's root, on top of all that is mounted.
    Root,
    /// At the first `length` bytes of the path, on `mount`, below whatever
    /// covers that directory since.
    Mount { mount: HeldMount, length: usize },
}
/// An absolute path and where its walk starts. The path itself says nothing of
/// a directory that something was mounted on later: a program in it, or with a
/// descriptor of it, still looks names up below that mount. Its text
/// ([`Self::shown`], [`Self::into_shown`], or as a `[u8]`) says it no more, and
/// what is made of that starts at the root.
#[derive(Clone)]
pub struct Route {
    start: Start,
    path: Vec<u8>,
}
impl Route {
    /// `path` walked from the machine's root.
    #[must_use]
    pub fn from_root(path: impl Into<Vec<u8>>) -> Self {
        Self {
            start: Start::Root,
            path: path.into(),
        }
    }
    /// The directory `path` on `mount`, below what covers it. Slashes after its
    /// name are no part of it.
    #[must_use]
    pub fn on(mount: HeldMount, mut path: Vec<u8>) -> Self {
        while path.len() > 1 && path.ends_with(b"/") {
            path.pop();
        }
        let length = path.len();
        Self {
            start: Start::Mount { mount, length },
            path,
        }
    }
    /// Whether its walk starts at the machine's root, where its text alone leads
    /// to the place too.
    #[must_use]
    pub fn is_from_root(&self) -> bool {
        matches!(self.start, Start::Root)
    }
    /// The path as programs are told it, and by its length: another place may
    /// have the same one.
    #[must_use]
    pub fn shown(&self) -> &[u8] {
        &self.path
    }
    /// [`Self::shown`], when the place itself is needed no more.
    #[must_use]
    pub fn into_shown(self) -> Vec<u8> {
        self.path
    }
    /// The place `rest` leads to from here, which may hold `..` and links.
    #[must_use]
    pub fn join(&self, rest: &[u8]) -> Self {
        let mut path = Vec::with_capacity(self.path.len() + 1 + rest.len());
        path.extend_from_slice(&self.path);
        if !path.ends_with(b"/") {
            path.push(b'/');
        }
        path.extend_from_slice(rest);
        Self {
            start: self.start.clone(),
            path,
        }
    }
    /// Where the walk starts, and what it looks up from there on.
    #[must_use]
    pub fn parted(&self) -> (Self, &[u8]) {
        match &self.start {
            Start::Root => (Self::from_root("/"), &self.path),
            Start::Mount { length, .. } => (self.prefix(*length), &self.path[*length..]),
        }
    }
    /// Puts a slash after the path, unless it has one.
    pub fn end_in_slash(&mut self) {
        if !self.path.ends_with(b"/") {
            self.path.push(b'/');
        }
    }
    /// Puts `text` after the path as it is, with no slash between.
    #[must_use]
    pub fn followed_by(mut self, text: &[u8]) -> Self {
        self.path.extend_from_slice(text);
        self
    }
    /// The first `length` bytes of the path, from the same start if that is
    /// in them, else from the root.
    #[must_use]
    pub fn prefix(&self, length: usize) -> Self {
        let start = match &self.start {
            Start::Mount { length: at, .. } if *at > length => Start::Root,
            start => start.clone(),
        };
        Self {
            start,
            path: self.path[..length].to_vec(),
        }
    }
    /// The mount the walk starts on and its directory there, if not at the
    /// root.
    pub(crate) fn start(&self) -> Option<(&HeldMount, &[u8])> {
        match &self.start {
            Start::Root => None,
            Start::Mount { mount, length } => Some((mount, &self.path[..*length])),
        }
    }
}
/// Its text ([`Self::shown`]), to look at: nothing here finds a file by it.
impl Deref for Route {
    type Target = [u8];
    fn deref(&self) -> &[u8] {
        &self.path
    }
}
/// By its text alone, as `[u8]` has no start.
impl<T: AsRef<[u8]> + ?Sized> PartialEq<T> for Route {
    fn eq(&self, text: &T) -> bool {
        self.path == text.as_ref()
    }
}
/// Of one path and one start.
impl PartialEq for Route {
    fn eq(&self, other: &Self) -> bool {
        let start = |place: &Self| place.start().map(|(on, at)| (on.unique(), at.len()));
        self.path == other.path && start(self) == start(other)
    }
}
impl Eq for Route {}
impl fmt::Debug for Route {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.path.escape_ascii())?;
        match self.start() {
            Some((on, at)) => write!(f, " from {} on {}", at.escape_ascii(), on.unique()),
            None => Ok(()),
        }
    }
}

/// What names a place to a call that changes mounts: a [`Route`], or a path from
/// the root.
pub trait Placed {
    fn text(&self) -> &[u8];
    /// [`Route::start`].
    fn begins(&self) -> Option<(&HeldMount, &[u8])> {
        None
    }
}
impl Placed for Route {
    fn text(&self) -> &[u8] {
        &self.path
    }
    fn begins(&self) -> Option<(&HeldMount, &[u8])> {
        self.start()
    }
}
impl Placed for [u8] {
    fn text(&self) -> &[u8] {
        self
    }
}
impl<const N: usize> Placed for [u8; N] {
    fn text(&self) -> &[u8] {
        self
    }
}
impl Placed for Vec<u8> {
    fn text(&self) -> &[u8] {
        self
    }
}
impl<T: Placed + ?Sized> Placed for &T {
    fn text(&self) -> &[u8] {
        (**self).text()
    }
    fn begins(&self) -> Option<(&HeldMount, &[u8])> {
        (**self).begins()
    }
}

/// What a [`Walks`] has its file system by.
pub trait OfFiles {
    fn files(&self) -> &dyn FileSystem;
}
impl OfFiles for Arc<dyn FileSystem> {
    fn files(&self) -> &dyn FileSystem {
        &**self
    }
}
impl OfFiles for &dyn FileSystem {
    fn files(&self) -> &dyn FileSystem {
        *self
    }
}
/// A file system whose files are found by [`Route`]s alone: a path from the
/// root has to be said to be one ([`Route::from_root`]). That is also how a
/// place is lost whose text alone was kept, as that of [`Self::walk_end`].
#[derive(Clone)]
pub struct Walks<F = Arc<dyn FileSystem>>(F);
impl Walks {
    #[must_use]
    pub fn new(fs: Arc<dyn FileSystem>) -> Self {
        Self(fs)
    }
    /// The file system for paths that are from the root, whatever names them.
    #[must_use]
    pub fn whole(&self) -> &Arc<dyn FileSystem> {
        &self.0
    }
    /// The file system in which [`Route::shown`] of `place` leads there. One
    /// whose mount this namespace has not is walked from the root.
    #[must_use]
    pub fn at(&self, place: &Route) -> Arc<dyn FileSystem> {
        let below = place.start().and_then(|(on, at)| self.0.below(on, &[at]));
        below.unwrap_or_else(|| Arc::clone(&self.0))
    }
}
impl<'a> Walks<&'a dyn FileSystem> {
    /// The walks of a file system that is another's.
    #[must_use]
    pub fn of(fs: &'a dyn FileSystem) -> Self {
        Self(fs)
    }
}
/// The calls of a [`FileSystem`], each on a [`Route`].
impl<F: OfFiles> Walks<F> {
    /// `call` on the file system of [`Walks::at`] and the path there.
    fn walked<T>(&self, route: &Route, call: impl FnOnce(&dyn FileSystem, &[u8]) -> T) -> T {
        let fs = self.0.files();
        match route.start().and_then(|(on, at)| fs.below(on, &[at])) {
            Some(below) => call(&*below, &route.path),
            None => call(fs, &route.path),
        }
    }
    /// The place `place` on the mount `on`, also below what covers it. By its
    /// path alone where nothing does, and without such a mount here.
    #[must_use]
    pub fn on(&self, on: Option<MountNumber>, place: &[u8]) -> Route {
        on.and_then(|on| self.covered(on, place))
            .unwrap_or_else(|| Route::from_root(place))
    }
    /// [`Self::on`], none where the path alone leads to the place.
    #[must_use]
    pub fn covered(&self, on: MountNumber, place: &[u8]) -> Option<Route> {
        let mount = self.0.files().covered_there(on, place)?;
        Some(Route::on(mount, place.to_vec()))
    }
    /// The directory that holds `place`, a path without `.`, `..`, links and
    /// spare slashes: the one the file is in, also below what covers it. The
    /// root for itself, for a path that names no directory, as the empty one of
    /// a file that has none, and for the root of a detached tree, which nothing
    /// holds.
    #[must_use]
    pub fn holder(&self, place: &Route) -> Route {
        let end = place.path.iter().rposition(|&b| b == b'/').unwrap_or(0);
        let above = || Route::from_root(&place.path[..end.max(1).min(place.path.len())]);
        match place.start() {
            Some((on, at)) if place.path == at => match self.0.files().above(on, at) {
                Some((on, above)) => Route::on(on, above),
                None => above(),
            },
            // Still in the directory it starts in, or that one.
            Some(_) => place.prefix(end.max(1)),
            None if place.path.is_empty() => Route::from_root("/"),
            None => above(),
        }
    }
    /// Where `..` leads from the directory `at`, a path as [`Self::holder`]
    /// takes: on top of what is mounted there.
    #[must_use]
    pub fn up(&self, at: &Route) -> Route {
        self.top(self.holder(at))
    }
    /// The directory `at`, or what is mounted there on top of it, where a walk
    /// that comes to it goes on.
    #[must_use]
    pub fn top(&self, at: Route) -> Route {
        match at.start() {
            // The walk to one farther down goes on top by itself.
            Some((on, start)) if at.path == start => self.0.files().on_top(on, start),
            _ => at,
        }
    }
    /// `place` without `.`, `..` and spare slashes, as
    /// [`crate::normalize_path`] takes them out.
    pub fn normalized(&self, place: &Route) -> Result<Route, Errno> {
        let path = crate::normalize_path(&place.path)?;
        if place.start().is_none() {
            return Ok(Route::from_root(path));
        }
        let (mut at, rest) = place.parted();
        for name in rest.split(|&b| b == b'/') {
            match name {
                b"" | b"." => {}
                b".." => at = self.up(&at),
                name => at = at.join(name),
            }
        }
        Ok(at)
    }
    /// The root that a `..` stays at, a path from the machine's.
    #[must_use]
    pub fn root(&self) -> &[u8] {
        self.0.files().root()
    }
    pub fn metadata(&self, route: &Route, follow: bool) -> Result<FileStat, Errno> {
        self.walked(route, |fs, path| fs.metadata(path, follow))
    }
    pub fn metadata_on(&self, route: &Route, follow: bool) -> Result<(FileStat, u64), Errno> {
        self.walked(route, |fs, path| fs.metadata_on(path, follow))
    }
    pub fn open(&self, route: &Route, flags: u32, mode: u32) -> Result<Arc<dyn FileHandle>, Errno> {
        self.walked(route, |fs, path| fs.open(path, flags, mode))
    }
    /// Where the walk of `route` ends, and whether there is a file.
    pub fn walk_end(&self, route: &Route, follow: bool) -> Option<(Route, bool)> {
        self.walked(route, |fs, path| fs.route_end(path, follow))
    }
    pub fn mkdir(&self, route: &Route, mode: u32) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.mkdir(path, mode))
    }
    pub fn unlink(&self, route: &Route, directory: bool) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.unlink(path, directory))
    }
    pub fn readlink(&self, route: &Route) -> Result<Vec<u8>, Errno> {
        self.walked(route, |fs, path| fs.readlink(path))
    }
    pub fn follow_link(&self, route: &Route) -> Result<Vec<u8>, Errno> {
        self.walked(route, |fs, path| fs.follow_link(path))
    }
    pub fn read_dir(&self, route: &Route) -> Result<Vec<DirectoryEntry>, Errno> {
        self.walked(route, |fs, path| fs.read_dir(path))
    }
    pub fn statfs(&self, route: &Route) -> Result<FsStats, Errno> {
        self.walked(route, |fs, path| fs.statfs(path))
    }
    pub fn make_socket(&self, route: &Route, mode: u32) -> Result<FileStat, Errno> {
        self.walked(route, |fs, path| fs.make_socket(path, mode))
    }
    pub fn make_fifo(&self, route: &Route, mode: u32) -> Result<FileStat, Errno> {
        self.walked(route, |fs, path| fs.make_fifo(path, mode))
    }
    pub fn tmpfile(
        &self,
        route: &Route,
        flags: u32,
        mode: u32,
    ) -> Result<Arc<dyn FileHandle>, Errno> {
        self.walked(route, |fs, path| fs.tmpfile(path, flags, mode))
    }
    pub fn with_xattrs(
        &self,
        route: &Route,
        follow: bool,
        f: &mut dyn FnMut(&mut Xattrs),
    ) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.with_xattrs(path, follow, f))
    }
    pub fn with_attributes(
        &self,
        route: &Route,
        follow: bool,
        f: &mut dyn FnMut(&mut u32),
    ) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.with_attributes(path, follow, f))
    }
    pub fn set_mode(&self, route: &Route, mode: u32) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.set_mode(path, mode))
    }
    pub fn set_owner(
        &self,
        route: &Route,
        follow: bool,
        uid: Option<u32>,
        gid: Option<u32>,
    ) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.set_owner(path, follow, uid, gid))
    }
    pub fn set_times(
        &self,
        route: &Route,
        follow: bool,
        atime: Option<i128>,
        mtime: Option<i128>,
    ) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.set_times(path, follow, atime, mtime))
    }
    pub fn device(&self, route: &Route) -> u64 {
        self.walked(route, |fs, path| fs.device(path))
    }
    pub fn device_at(&self, route: &Route, follow: bool) -> u64 {
        self.walked(route, |fs, path| fs.device_at(path, follow))
    }
    pub fn mount_on(&self, route: &Route, follow: bool) -> (u64, u64) {
        self.walked(route, |fs, path| fs.mount_on(path, follow))
    }
    pub fn mount_id(&self, route: &Route) -> u64 {
        self.walked(route, |fs, path| fs.mount_id(path))
    }
    pub fn mount_unique(&self, route: &Route) -> Option<u64> {
        self.walked(route, |fs, path| fs.mount_unique(path))
    }
    pub fn mount_id_at(&self, route: &Route, follow: bool) -> u64 {
        self.walked(route, |fs, path| fs.mount_id_at(path, follow))
    }
    pub fn mount_root(&self, route: &Route) -> Vec<u8> {
        self.walked(route, |fs, path| fs.mount_root(path))
    }
    pub fn held_mount(&self, route: &Route, follow: bool) -> Option<HeldMount> {
        self.walked(route, |fs, path| fs.held_mount(path, follow))
    }
    pub fn held_there(&self, route: &Route) -> Option<HeldMount> {
        self.walked(route, |fs, path| fs.held_there(path))
    }
    pub fn mount_pin(&self, route: &Route) -> Option<MountPin> {
        self.walked(route, |fs, path| fs.mount_pin(path))
    }
    pub fn statfs_flags(&self, route: &Route) -> u64 {
        self.walked(route, |fs, path| fs.statfs_flags(path))
    }
    pub fn read_only(&self, route: &Route, follow: bool) -> ReadOnly {
        self.walked(route, |fs, path| fs.read_only(path, follow))
    }
    pub fn memory_path(&self, route: &Route, inode: u64) -> Option<Vec<u8>> {
        self.walked(route, |fs, path| fs.memory_path(path, inode))
    }
    /// `call` on the names `old` and `new`, which one file system walks: two
    /// that start in different directories are walked first to the directories
    /// that hold them, which have to be on one mount (`EXDEV`).
    fn both<T>(
        &self,
        (old, new): (&Route, &Route),
        call: impl FnOnce(&dyn FileSystem, &[u8], &[u8]) -> Result<T, Errno>,
    ) -> Result<T, Errno> {
        let same = match (old.start(), new.start()) {
            (Some((on, at)), Some((to_on, to))) => on.unique() == to_on.unique() && at == to,
            (None, None) => true,
            _ => false,
        };
        if same {
            return self.walked(old, |fs, _| call(fs, &old.path, &new.path));
        }
        let end = |name: &Route| {
            let named =
                name.path.len() - name.path.iter().rev().take_while(|b| **b == b'/').count();
            let at = name.path[..named].iter().rposition(|&b| b == b'/');
            let at = at.ok_or(Errno::ENOENT)?;
            let directory = name.prefix(at.max(1));
            self.metadata(&directory, true)?;
            let on = self.held_mount(&directory, true).ok_or(Errno(18))?;
            let (directory, _) = self.walk_end(&directory, true).ok_or(Errno::ENOENT)?;
            let whole = Route::from_root(&directory.path[..]).join(&name.path[at + 1..]);
            Ok::<_, Errno>((on, directory.path, whole.path))
        };
        let ((on, from, old), (to_on, to, new)) = (end(old)?, end(new)?);
        if on.unique() != to_on.unique() {
            return Err(Errno(18)); // EXDEV
        }
        let fs = self.0.files().below(&on, &[&from, &to]);
        call(&*fs.ok_or(Errno::ENOENT)?, &old, &new)
    }
    pub fn link(&self, old: &Route, new: &Route) -> Result<(), Errno> {
        self.both((old, new), |fs, old, new| fs.link(old, new))
    }
    pub fn rename_with(&self, old: &Route, new: &Route, flags: u32) -> Result<(), Errno> {
        self.both((old, new), |fs, old, new| fs.rename_with(old, new, flags))
    }
    pub fn symlink(&self, target: &[u8], route: &Route) -> Result<(), Errno> {
        self.walked(route, |fs, path| fs.symlink(target, path))
    }
    pub fn link_file(&self, file: &dyn FileHandle, new: &Route) -> Result<(), Errno> {
        self.walked(new, |fs, path| fs.link_file(file, path))
    }
    #[must_use]
    pub fn mounts(&self) -> Vec<MountPoint> {
        self.0.files().mounts()
    }
    #[must_use]
    pub fn any_read_only(&self) -> bool {
        self.0.files().any_read_only()
    }
}

#[cfg(test)]
#[path = "route_tests.rs"]
mod tests;
