//! The names in devtmpfs, one file system for the whole machine: the
//! kernel's nodes and links in `/dev`, the directories others are mounted on
//! there, and the names root adds. The names are kept in a tree as tmpfs
//! keeps its own, so root removes, renames and links a node of the kernel's
//! as any other file; what a node is stays with its inode
//! ([`crate::devices::numbered`]), whatever its names are.
//!
//! The kernel finds a node by its path from the machine's root. Until root
//! changes a name of a node, the paths are the ones the machine starts with
//! ([`crate::devices::entry`]), and nothing is looked up in the tree. An open
//! node whose last name is gone has a path no program can write
//! ([`gone_path`]), by which the kernel still finds it.
use crate::devices::{Changes, Entry};
use paludarium_host::{FileHandle, FileStat, HostFs};
use paludarium_types::Errno;
use paludarium_vfs::{FileSystem, GeneratedBacking, MemFs};
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

/// The directories in devtmpfs that other file systems are mounted on in
/// the kernel's own `/dev`, which systemd makes there: plain ones, that any
/// other mount of devtmpfs shows.
const MOUNT_POINTS: [&str; 3] = ["pts", "shm", "mqueue"];
/// The first inode of a name that is no node of the kernel's.
const FIRST_INODE: u64 = 1024;
/// `RENAME_EXCHANGE`.
const EXCHANGE: u32 = 2;

/// devtmpfs's names.
pub(crate) struct Names {
    tree: MemFs,
    nodes: Arc<Changes>,
    /// Whether a name of a node of the kernel's was changed.
    changed: AtomicBool,
    /// Each name of a node of the kernel's, by its path in devtmpfs.
    places: Mutex<BTreeMap<Vec<u8>, Arc<Place>>>,
}
/// A name of a node, as Linux's dentry: where it is now.
#[derive(Debug)]
struct Place {
    inode: u64,
    /// Whether it was renamed or removed.
    moved: AtomicBool,
    /// Its path in devtmpfs, the last one once it is removed, and whether
    /// it is.
    at: Mutex<(Vec<u8>, bool)>,
}
impl Place {
    fn new(inode: u64, path: &[u8]) -> Arc<Self> {
        Arc::new(Self {
            inode,
            moved: AtomicBool::new(false),
            at: Mutex::new((path.to_vec(), false)),
        })
    }
    /// It is at `path` now, or it was the last when it is `gone`.
    fn put(&self, path: &[u8], gone: bool) {
        *self.at.lock().unwrap_or_else(PoisonError::into_inner) = (path.to_vec(), gone);
        self.moved.store(true, Ordering::SeqCst);
    }
    fn at(&self) -> (Vec<u8>, bool) {
        self.at
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone()
    }
}
/// The path the kernel finds node `inode` by once its name `path` in
/// devtmpfs is removed: one name in `/dev`, which a walk takes as any other
/// there, with a NUL at its end when `path` was in a directory below.
fn gone_path(inode: u64, path: &[u8]) -> Vec<u8> {
    let below: &[u8] = if beside_pts(path) { b"" } else { b"\0" };
    [b"/dev/\0", inode.to_string().as_bytes(), below].concat()
}
/// Whether `path` in devtmpfs is a name in its root, where `pts` is.
fn beside_pts(path: &[u8]) -> bool {
    path.iter().rposition(|&b| b == b'/') == Some(0)
}
/// The inode in a path [`gone_path`] gives.
fn gone_inode(path: &[u8]) -> Option<u64> {
    let rest = path.strip_prefix(b"/dev/\0")?;
    let digits = rest.strip_suffix(b"\0").unwrap_or(rest);
    std::str::from_utf8(digits).ok()?.parse().ok()
}

/// The name an open node of the kernel's was opened by.
#[derive(Debug)]
pub(crate) struct OpenNode {
    place: Arc<Place>,
    /// The path of the mount it was opened through, when that is not the
    /// kernel's own `/dev`; an empty one of a mount of the node alone.
    mount: Option<Vec<u8>>,
}
impl OpenNode {
    /// Whether its name was renamed or removed, since it was opened or
    /// before.
    pub(crate) fn moved(&self) -> bool {
        self.place.moved.load(Ordering::SeqCst)
    }
    /// The path the kernel finds it by now.
    pub(crate) fn path(&self) -> Vec<u8> {
        match self.place.at() {
            (path, true) => gone_path(self.place.inode, &path),
            (path, false) => [b"/dev", &path[..]].concat(),
        }
    }
    /// What a mount of the node alone keeps, to find it once its name
    /// changes: mountinfo shows the name as it is now, `//deleted` for a
    /// removed one.
    pub(crate) fn kept(this: Arc<Self>) -> paludarium_vfs::Kept {
        let node = Arc::clone(&this);
        let root = move || match node.place.at() {
            (path, true) => [&path[..], b"//deleted"].concat(),
            (path, false) => path,
        };
        paludarium_vfs::Kept(this, None, Some(Arc::new(root)))
    }
    /// The path now of the node a mount that keeps `kept` is of, when its
    /// name was renamed or removed.
    pub(crate) fn mounted(kept: Option<&paludarium_vfs::Kept>) -> Option<Vec<u8>> {
        let node = kept?.0.downcast_ref::<Self>()?;
        node.moved().then(|| node.path())
    }
    /// The place it is shown at now, for one a mount showed at `shown` when
    /// it was opened.
    pub(crate) fn shown(&self, shown: &[u8]) -> Vec<u8> {
        match &self.mount {
            Some(mount) if !mount.is_empty() => [&mount[..], &self.place.at().0].concat(),
            _ => shown.to_vec(),
        }
    }
    /// What its link in `/proc/self/fd` reads, but for the mark of a
    /// removed one: its place on the mount that showed it at `shown`, or
    /// its path in the kernel's own `/dev`; and whether it is removed.
    pub(crate) fn name(&self, shown: Option<&[u8]>) -> (Vec<u8>, bool) {
        let (path, gone) = self.place.at();
        let name = match shown {
            Some(shown) => self.shown(shown),
            None => [b"/dev", &path[..]].concat(),
        };
        (name, gone)
    }
}

impl Names {
    /// The names a machine starts with, whose times are from `host`'s
    /// realtime clock; `nodes` keeps what is changed of the nodes.
    pub(crate) fn new(
        host: Option<&Arc<dyn paludarium_host::Host>>,
        nodes: &Arc<Changes>,
    ) -> Arc<Self> {
        let tree = match host {
            Some(host) => {
                let host = Arc::clone(host);
                MemFs::with_clock(Arc::new(move || {
                    host.clock(paludarium_host::ClockId::Realtime)
                }))
            }
            None => MemFs::new(),
        };
        let _ = tree.set_mode(b"/", 0o755);
        let mut places = BTreeMap::new();
        for (name, inode, entry) in crate::devices::nodes() {
            let path = [b"/", name].concat();
            tree.number_from(inode);
            let _ = match entry {
                Entry::Link(target) => tree.symlink(target, &path),
                _ => tree.make_node(&path, crate::devices::stat(entry).mode),
            };
            places.insert(path.clone(), Place::new(inode, &path));
        }
        tree.number_from(FIRST_INODE);
        for name in MOUNT_POINTS {
            let _ = tree.mkdir(format!("/{name}").as_bytes(), 0o755);
        }
        Arc::new(Self {
            tree,
            nodes: Arc::clone(nodes),
            changed: AtomicBool::new(false),
            places: Mutex::new(places),
        })
    }
    fn places(&self) -> MutexGuard<'_, BTreeMap<Vec<u8>, Arc<Place>>> {
        self.places.lock().unwrap_or_else(PoisonError::into_inner)
    }
    /// The file system behind the kernel's own `/dev`.
    pub(crate) fn here(self: &Arc<Self>) -> GeneratedBacking {
        self.mounted(false)
    }
    /// The file system behind a mount of devtmpfs away from there: the
    /// nodes are stand-ins a walk goes through, which the kernel then finds
    /// by their paths.
    pub(crate) fn elsewhere(self: &Arc<Self>) -> GeneratedBacking {
        self.mounted(true)
    }
    fn mounted(self: &Arc<Self>, elsewhere: bool) -> GeneratedBacking {
        GeneratedBacking(Arc::new(Mounted {
            names: Arc::clone(self),
            elsewhere,
        }))
    }
    /// The node at `path` in devtmpfs, its last link not followed.
    fn node(&self, path: &[u8]) -> Option<Entry> {
        if path.ends_with(b"/") {
            return None;
        }
        let stat = self.tree.metadata(path, false).ok()?;
        crate::devices::numbered(stat.inode)
    }
    /// What the path `path` from the machine's root names in `/dev`, as
    /// [`crate::devices::entry`] with the names there now.
    pub(crate) fn entry(&self, path: &[u8]) -> Option<Entry> {
        if !path.starts_with(b"/dev/") || !self.changed.load(Ordering::SeqCst) {
            return crate::devices::entry(path);
        }
        if let Some(inode) = gone_inode(path) {
            return crate::devices::numbered(inode);
        }
        match crate::devices::entry(path) {
            Some(entry) if !crate::devices::is_node(entry) => Some(entry),
            _ => self.node(&path[4..]),
        }
    }
    /// Whether the node at `path` from the machine's root is in `/dev`
    /// itself, where devpts is on `pts` beside it.
    pub(crate) fn beside_pts(&self, path: &[u8]) -> bool {
        match gone_inode(path) {
            Some(_) => !path.ends_with(b"\0"),
            None => beside_pts(path.strip_prefix(b"/dev").unwrap_or(path)),
        }
    }
    /// A path through one of the links, with the link replaced by its
    /// target (`/dev/fd/3` is `/proc/self/fd/3`); `None` for any other
    /// path, and for a link itself.
    pub(crate) fn through_link(&self, path: &[u8]) -> Option<Vec<u8>> {
        let name = path.strip_prefix(b"/dev/")?;
        name.iter()
            .enumerate()
            .filter(|&(_, &b)| b == b'/')
            .find_map(|(end, _)| match self.entry(&path[..5 + end])? {
                Entry::Link(target) => Some([target, &path[5 + end..]].concat()),
                _ => None,
            })
    }
    /// Whether `file`, a path from the machine's root, is a name in `/dev`
    /// that is no node of the kernel's, nor one in a file system the kernel
    /// makes there: one root added, or none yet.
    pub(crate) fn added(&self, file: &[u8]) -> bool {
        let Some(name) = file.strip_prefix(b"/dev/") else {
            return false;
        };
        let dir = match name.iter().rposition(|&b| b == b'/') {
            Some(i) => &file[..5 + i],
            None => b"/dev",
        };
        self.entry(file).is_none() && (dir == b"/dev" || self.entry(dir).is_none())
    }
    /// Whether `file`, a path from the machine's root of a file on a mount
    /// of devtmpfs that is not the kernel's own `/dev`, is no node of the
    /// kernel's: the tree alone has it.
    pub(crate) fn held(&self, file: &[u8]) -> bool {
        self.added(file) || mount_point(file)
    }
    /// `/dev`'s `stat`: its mode, owner and time as `nodes` keeps them, and
    /// the size and link count tmpfs gives a directory.
    pub(crate) fn root_stat(&self) -> FileStat {
        let stat = self.nodes.stat(Entry::Directory);
        match self.tree.metadata(b"/", true) {
            Ok(held) => FileStat {
                size: held.size,
                links: held.links,
                ..stat
            },
            Err(_) => stat,
        }
    }
    /// `/dev`'s entries: `.`, `..` (the root, with inode `root`), the
    /// names a machine starts with, then those root added.
    pub(crate) fn entries(&self, root: u64) -> Result<Vec<paludarium_host::DirectoryEntry>, Errno> {
        let mut entries = self.tree.read_dir(b"/")?;
        if let Some(parent) = entries.iter_mut().find(|entry| entry.name == b"..") {
            parent.inode = root;
        }
        // By name in each part, as the tree lists them.
        entries.sort_by_key(|entry| {
            !(entry.inode < FIRST_INODE || mount_point(&[b"/dev/", &entry.name[..]].concat()))
        });
        Ok(entries)
    }
    /// What an open of the node at `path` from the machine's root, which a
    /// mount showed at `shown`, keeps of its name; none for no node.
    pub(crate) fn opened(&self, path: &[u8], shown: Option<&[u8]>) -> Option<Arc<OpenNode>> {
        let inside = path.strip_prefix(b"/dev")?;
        let place = Arc::clone(self.places().get(inside)?);
        let mount = shown.map(|shown| shown.strip_suffix(inside).unwrap_or_default().to_vec());
        Some(Arc::new(OpenNode { place, mount }))
    }
    /// The inode and link count at `path` in devtmpfs, of a node of the
    /// kernel's.
    fn counted(&self, path: &[u8]) -> Option<(u64, u64)> {
        let stat = self.tree.metadata(path, false).ok()?;
        crate::devices::numbered(stat.inode).map(|_| (stat.inode, stat.links))
    }
    /// Node `inode` has `links` names now.
    fn count(&self, inode: u64, links: u64) {
        if let Some(entry) = crate::devices::numbered(inode) {
            self.nodes.set_links(entry, links);
        }
    }
    fn unlink(&self, path: &[u8], directory: bool) -> Result<(), Errno> {
        let mut places = self.places();
        let node = self.counted(path);
        if node.is_some() {
            self.changed.store(true, Ordering::SeqCst);
        }
        self.tree.unlink(path, directory)?;
        if let Some((inode, links)) = node {
            self.count(inode, links - 1);
            if let Some(place) = places.remove(path) {
                place.put(path, true);
            }
        }
        Ok(())
    }
    fn link(&self, old: &[u8], new: &[u8]) -> Result<(), Errno> {
        let mut places = self.places();
        let node = self.counted(old);
        if node.is_some() {
            self.changed.store(true, Ordering::SeqCst);
        }
        self.tree.link(old, new)?;
        if let Some((inode, links)) = node {
            self.count(inode, links + 1);
            places.insert(new.to_vec(), Place::new(inode, new));
        }
        Ok(())
    }
    fn rename(&self, old: &[u8], new: &[u8], flags: u32) -> Result<(), Errno> {
        let mut places = self.places();
        let (from, to) = (self.counted(old), self.counted(new));
        if from.is_some() || to.is_some() {
            self.changed.store(true, Ordering::SeqCst);
        }
        self.tree.rename_with(old, new, flags)?;
        // Two names of one file both stay.
        if old == new || from.is_some() && from == to {
            return Ok(());
        }
        // The names that move: of a node, or in a directory.
        let mut take = |dir: &[u8]| -> Vec<(Vec<u8>, Arc<Place>)> {
            let below = [dir, b"/"].concat();
            let names: Vec<_> = places
                .keys()
                .filter(|path| *path == dir || path.starts_with(&below))
                .cloned()
                .collect();
            names
                .into_iter()
                .filter_map(|path| {
                    let place = places.remove(&path)?;
                    Some((path[dir.len()..].to_vec(), place))
                })
                .collect()
        };
        let (moving, there) = (take(old), take(new));
        for (rest, place) in moving {
            let path = [new, &rest].concat();
            place.put(&path, false);
            places.insert(path, place);
        }
        if flags == EXCHANGE {
            for (rest, place) in there {
                let path = [old, &rest].concat();
                place.put(&path, false);
                places.insert(path, place);
            }
        } else if let Some((inode, links)) = to {
            self.count(inode, links - 1);
            for (_, place) in there {
                place.put(new, true);
            }
        }
        Ok(())
    }
}
/// Whether `file`, a path from the machine's root, is one of
/// [`MOUNT_POINTS`] in `/dev` or below it, which devtmpfs has as plain
/// directories where nothing is mounted on them.
fn mount_point(file: &[u8]) -> bool {
    file.strip_prefix(b"/dev/").is_some_and(|name| {
        let first = name.split(|&b| b == b'/').next().unwrap_or_default();
        MOUNT_POINTS.iter().any(|dir| dir.as_bytes() == first)
    })
}

/// devtmpfs's file system as a mount of it has it behind it
/// ([`Names::here`], [`Names::elsewhere`]).
struct Mounted {
    names: Arc<Names>,
    elsewhere: bool,
}
impl HostFs for Mounted {
    fn open(&self, path: &[u8], flags: u32, mode: u32) -> Result<Arc<dyn FileHandle>, Errno> {
        // The kernel opens its own nodes.
        if self.names.node(path).is_some() {
            return Err(Errno::ENOENT);
        }
        self.names.tree.open(path, flags, mode)
    }
    fn metadata(&self, path: &[u8], follow: bool) -> Result<FileStat, Errno> {
        let device = |entry: Entry| !matches!(entry, Entry::Link(_));
        if self.elsewhere
            && !self.names.held(&[b"/dev", path].concat())
            && !self.names.node(path).is_some_and(device)
        {
            return Ok(FileStat {
                mode: 0o040_555,
                links: 2,
                ..FileStat::default()
            });
        }
        if let Some(entry) = self.names.node(path) {
            let mut stat = self.names.nodes.stat(entry);
            // The kernel's own, which a call finds by its path there.
            if !self.elsewhere {
                stat.mode |= paludarium_vfs::ONLY_A_NAME;
            }
            return Ok(stat);
        }
        self.names.tree.metadata(path, follow)
    }
    fn mkdir(&self, path: &[u8], mode: u32) -> Result<(), Errno> {
        self.names.tree.mkdir(path, mode)
    }
    fn unlink(&self, path: &[u8], directory: bool) -> Result<(), Errno> {
        self.names.unlink(path, directory)
    }
    fn link(&self, old: &[u8], new: &[u8]) -> Result<(), Errno> {
        self.names.link(old, new)
    }
    fn symlink(&self, target: &[u8], path: &[u8]) -> Result<(), Errno> {
        self.names.tree.symlink(target, path)
    }
    fn readlink(&self, path: &[u8]) -> Result<Vec<u8>, Errno> {
        self.names.tree.readlink(path)
    }
    fn follow_link(&self, path: &[u8]) -> Result<Vec<u8>, Errno> {
        self.names.tree.follow_link(path)
    }
    fn rename(&self, old: &[u8], new: &[u8]) -> Result<(), Errno> {
        self.names.rename(old, new, 0)
    }
    fn rename_with(&self, old: &[u8], new: &[u8], flags: u32) -> Result<(), Errno> {
        self.names.rename(old, new, flags)
    }
    fn read_dir(&self, path: &[u8]) -> Result<Vec<paludarium_host::DirectoryEntry>, Errno> {
        self.names.tree.read_dir(path)
    }
    fn statfs(&self, path: &[u8]) -> Result<paludarium_host::FsStats, Errno> {
        self.names.tree.statfs(path)
    }
    fn make_socket(&self, path: &[u8], mode: u32) -> Result<FileStat, Errno> {
        self.names.tree.make_socket(path, mode)
    }
    fn make_fifo(&self, path: &[u8], mode: u32) -> Result<FileStat, Errno> {
        self.names.tree.make_fifo(path, mode)
    }
    fn tmpfile(&self, dir: &[u8], flags: u32, mode: u32) -> Result<Arc<dyn FileHandle>, Errno> {
        self.names.tree.tmpfile(dir, flags, mode)
    }
    fn link_file(&self, file: &dyn FileHandle, new: &[u8]) -> Result<(), Errno> {
        self.names.tree.link_file(file, new)
    }
    fn with_xattrs(
        &self,
        path: &[u8],
        follow: bool,
        f: &mut dyn FnMut(&mut paludarium_host::Xattrs),
    ) -> Result<(), Errno> {
        self.names.tree.with_xattrs(path, follow, f)
    }
    fn with_attributes(
        &self,
        path: &[u8],
        follow: bool,
        f: &mut dyn FnMut(&mut u32),
    ) -> Result<(), Errno> {
        self.names.tree.with_attributes(path, follow, f)
    }
    fn set_mode(&self, path: &[u8], mode: u32) -> Result<(), Errno> {
        self.names.tree.set_mode(path, mode)
    }
    fn set_owner(
        &self,
        path: &[u8],
        follow: bool,
        uid: Option<u32>,
        gid: Option<u32>,
    ) -> Result<(), Errno> {
        self.names.tree.set_owner(path, follow, uid, gid)
    }
    fn set_times(
        &self,
        path: &[u8],
        follow: bool,
        atime: Option<i128>,
        mtime: Option<i128>,
    ) -> Result<(), Errno> {
        self.names.tree.set_times(path, follow, atime, mtime)
    }
}
impl FileSystem for Mounted {}

#[cfg(test)]
mod tests {
    #![allow(clippy::unwrap_used)]
    use super::*;

    #[test]
    fn the_names_a_machine_starts_with() {
        let nodes = Arc::default();
        let names = Names::new(None, &nodes);
        assert_eq!(
            names.through_link(b"/dev/fd/3"),
            Some(b"/proc/self/fd/3".to_vec())
        );
        assert_eq!(names.through_link(b"/dev/fd"), None);
        assert_eq!(names.through_link(b"/dev/fdx/3"), None);
        let listed = names.entries(7).unwrap();
        let listed_names: Vec<_> = listed.iter().map(|e| e.name.clone()).collect();
        assert_eq!(
            listed_names[..4],
            [
                b".".to_vec(),
                b"..".to_vec(),
                b"fd".to_vec(),
                b"full".to_vec()
            ]
        );
        // Each entry's inode is the one its stat reports.
        assert_eq!(listed[1].inode, 7);
        assert_eq!(listed[0].inode, names.root_stat().inode);
        for e in &listed[2..] {
            let path = [&b"/dev/"[..], &e.name].concat();
            assert_eq!(
                names.entry(&path).map_or(e.inode, |entry| match entry {
                    Entry::Pts | Entry::Mqueue => e.inode,
                    entry => nodes.stat(entry).inode,
                }),
                e.inode
            );
        }
    }
}
