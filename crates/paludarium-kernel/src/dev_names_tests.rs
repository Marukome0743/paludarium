//! Root renaming, swapping, linking and removing the kernel's own nodes and
//! links in `/dev`. The expected results are Linux 7.4's.
#![allow(clippy::unwrap_used, clippy::panic)]
use crate::nosymfollow_tests::Env;
use paludarium_types::GuestAddr;

const OUT: u64 = 0x60_4000;
const FDCWD: u64 = -100_i64 as u64;
const READ: u64 = 0;
const WRITE: u64 = 1;
const OPEN: u64 = 2;
const CLOSE: u64 = 3;
const FSTAT: u64 = 5;
const SETUID: u64 = 105;
const RENAME: u64 = 82;
const MKDIR: u64 = 83;
const LINK: u64 = 86;
const UNLINK: u64 = 87;
const SYMLINK: u64 = 88;
const READLINK: u64 = 89;
const CHMOD: u64 = 90;
const TRUNCATE: u64 = 76;
const CHROOT: u64 = 161;
const MOUNT: u64 = 165;
const FSTATFS: u64 = 138;
const RENAMEAT2: u64 = 316;
const NEWFSTATAT: u64 = 262;
const OPEN_TREE: u64 = 428;
const OPEN_TREE_CLONE: u64 = 1;
const AT_EMPTY_PATH: u64 = 0x1000;
const MS_BIND: u64 = 4096;
const WRONLY_CREAT_EXCL: u64 = 0o301;
const EXCHANGE: u64 = 2;

const EPERM: i64 = -1;
const ENOENT: i64 = -2;
const EACCES: i64 = -13;
const EBUSY: i64 = -16;
const EEXIST: i64 = -17;
const EXDEV: i64 = -18;
const ENOSPC: i64 = -28;

/// `/dev/full`'s and `/dev/zero`'s device numbers.
const FULL: u64 = 0x107;
const ZERO: u64 = 0x105;

/// The device number and link count of the `stat` at `OUT`.
fn shown(e: &Env) -> (u64, u64) {
    let word = |at| e.m.read_u64(GuestAddr(OUT + at)).unwrap();
    (word(40), word(16))
}
/// `path`'s device number and link count, or the error.
fn node(e: &mut Env, path: &str) -> Result<(u64, u64), i64> {
    match e.stat(path) {
        0 => Ok(shown(e)),
        error => Err(error),
    }
}
/// The same of the descriptor `fd`, and the name its link gives.
fn held(e: &mut Env, fd: i64) -> (u64, u64, String) {
    assert_eq!(e.call(FSTAT, [fd as u64, OUT, 0, 0, 0]), 0);
    let (rdev, links) = shown(e);
    (rdev, links, target(e, &format!("/proc/self/fd/{fd}")))
}
fn target(e: &mut Env, path: &str) -> String {
    let n = e.on(READLINK, path, [OUT, 256]);
    let mut name = vec![0; usize::try_from(n).unwrap()];
    e.m.read(GuestAddr(OUT), &mut name).unwrap();
    String::from_utf8(name).unwrap()
}
fn renamed(e: &mut Env, old: &str, new: &str, flags: u64) -> i64 {
    let (old, new) = (e.put(0, old), e.put(1, new));
    e.call(RENAMEAT2, [FDCWD, old, FDCWD, new, flags])
}
/// What a byte written to `path` gives: `ENOSPC` from `/dev/full`.
fn written(e: &mut Env, path: &str) -> i64 {
    let fd = e.on(OPEN, path, [1, 0]);
    if fd < 0 {
        return fd;
    }
    let n = e.call(WRITE, [fd as u64, OUT, 1, 0, 0]);
    e.call(CLOSE, [fd as u64, 0, 0, 0, 0]);
    n
}

/// A node renamed is the same device at its new name, and none at the old
/// one, for its open files too.
#[test]
fn a_node_goes_with_its_name() {
    let mut e = Env::new();
    let fd = e.on(OPEN, "/dev/full", [1, 0]);
    assert_eq!(e.two(RENAME, "/dev/full", "/dev/x"), 0);
    assert_eq!(node(&mut e, "/dev/full"), Err(ENOENT));
    assert_eq!(written(&mut e, "/dev/full"), ENOENT);
    assert_eq!(node(&mut e, "/dev/x"), Ok((FULL, 1)));
    assert_eq!(written(&mut e, "/dev/x"), ENOSPC);
    assert_eq!(held(&mut e, fd), (FULL, 1, "/dev/x".into()));
    // What is changed of it stays with it.
    assert_eq!(e.on(CHMOD, "/dev/x", [0o600, 0]), 0);
    assert_eq!(e.on(MKDIR, "/dev/dir", [0o755, 0]), 0);
    assert_eq!(e.two(RENAME, "/dev/x", "/dev/dir/in"), 0);
    assert_eq!(e.two(RENAME, "/dev/dir", "/dev/moved"), 0);
    assert_eq!(e.stat("/dev/moved/in"), 0);
    assert_eq!(e.m.read_u64(GuestAddr(OUT + 24)).unwrap() as u32, 0o20_600);
    assert_eq!(written(&mut e, "/dev/moved/in"), ENOSPC);
    assert_eq!(held(&mut e, fd).2, "/dev/moved/in");
    // The old name is free for a file.
    e.make("/dev/full");
    assert_eq!(written(&mut e, "/dev/full"), 1);
    assert_eq!(written(&mut e, &format!("/proc/self/fd/{fd}")), ENOSPC);
}

/// A node whose last name goes stays with its open files.
#[test]
fn a_removed_node_stays_open() {
    let mut e = Env::new();
    let fd = e.on(OPEN, "/dev/full", [1, 0]);
    assert_eq!(e.on(UNLINK, "/dev/full", [0, 0]), 0);
    assert_eq!(e.on(UNLINK, "/dev/full", [0, 0]), ENOENT);
    assert_eq!(held(&mut e, fd), (FULL, 0, "/dev/full (deleted)".into()));
    assert_eq!(e.call(WRITE, [fd as u64, OUT, 1, 0, 0]), ENOSPC);
    assert_eq!(e.call(FSTATFS, [fd as u64, OUT, 0, 0, 0]), 0);
    // A file at the name is not what the descriptor leads to.
    assert_eq!(e.on(OPEN, "/dev/full", [WRONLY_CREAT_EXCL, 0o600]), fd + 1);
    assert_eq!(e.call(WRITE, [fd as u64 + 1, OUT, 1, 0, 0]), 1);
    assert_eq!(written(&mut e, &format!("/proc/self/fd/{fd}")), ENOSPC);
    // One replaced goes as one removed.
    let zero = e.on(OPEN, "/dev/zero", [0, 0]);
    assert_eq!(e.two(RENAME, "/dev/null", "/dev/zero"), 0);
    assert_eq!(node(&mut e, "/dev/zero"), Ok((0x103, 1)));
    assert_eq!(held(&mut e, zero), (ZERO, 0, "/dev/zero (deleted)".into()));
    assert_eq!(e.call(READ, [zero as u64, OUT, 1, 0, 0]), 1);
}

/// `RENAME_NOREPLACE` and `RENAME_EXCHANGE` of nodes and files.
#[test]
fn nodes_and_files_are_swapped() {
    let mut e = Env::new();
    let fd = e.on(OPEN, "/dev/full", [1, 0]);
    assert_eq!(renamed(&mut e, "/dev/full", "/dev/zero", 1), EEXIST);
    assert_eq!(renamed(&mut e, "/dev/full", "/dev/none", EXCHANGE), ENOENT);
    assert_eq!(renamed(&mut e, "/dev/full", "/dev/zero", EXCHANGE), 0);
    assert_eq!(node(&mut e, "/dev/zero"), Ok((FULL, 1)));
    assert_eq!(node(&mut e, "/dev/full"), Ok((ZERO, 1)));
    assert_eq!(held(&mut e, fd).2, "/dev/zero");
    e.make("/dev/file");
    assert_eq!(renamed(&mut e, "/dev/file", "/dev/zero", EXCHANGE), 0);
    assert_eq!(node(&mut e, "/dev/file"), Ok((FULL, 1)));
    assert_eq!(node(&mut e, "/dev/zero"), Ok((0, 1)));
    assert_eq!(written(&mut e, "/dev/file"), ENOSPC);
    assert_eq!(written(&mut e, "/dev/zero"), 1);
    assert_eq!(held(&mut e, fd).2, "/dev/file");
}

/// A second name of a node is the same file, and either may go.
#[test]
fn a_node_has_more_names() {
    let mut e = Env::new();
    assert_eq!(e.two(LINK, "/dev/full", "/dev/zero"), EEXIST);
    assert_eq!(e.two(LINK, "/dev/full", "/tmp/x"), EXDEV);
    assert_eq!(e.two(LINK, "/dev/full", "/dev/x"), 0);
    assert_eq!(node(&mut e, "/dev/x"), Ok((FULL, 2)));
    let (first, second) = (
        e.on(OPEN, "/dev/full", [1, 0]),
        e.on(OPEN, "/dev/x", [1, 0]),
    );
    // Two names of one file both stay.
    assert_eq!(e.two(RENAME, "/dev/x", "/dev/full"), 0);
    assert_eq!(node(&mut e, "/dev/full"), Ok((FULL, 2)));
    assert_eq!(e.on(UNLINK, "/dev/full", [0, 0]), 0);
    assert_eq!(held(&mut e, first), (FULL, 1, "/dev/full (deleted)".into()));
    assert_eq!(held(&mut e, second), (FULL, 1, "/dev/x".into()));
}

/// The links to `/proc/self/fd` go too, and lead there from a new name.
#[test]
fn the_links_are_renamed_and_removed() {
    let mut e = Env::new();
    let fd = e.on(OPEN, "/dev/full", [1, 0]);
    assert_eq!(e.two(RENAME, "/dev/fd", "/dev/x"), 0);
    assert_eq!(target(&mut e, "/dev/x"), "/proc/self/fd");
    assert_eq!(written(&mut e, &format!("/dev/x/{fd}")), ENOSPC);
    assert_eq!(e.stat(&format!("/dev/fd/{fd}")), ENOENT);
    assert_eq!(e.on(UNLINK, "/dev/x", [0, 0]), 0);
    assert_eq!(e.stat("/dev/x"), ENOENT);
    assert_eq!(e.two(SYMLINK, "/proc/self/fd", "/dev/fd"), 0);
    assert_eq!(written(&mut e, &format!("/dev/fd/{fd}")), ENOSPC);
}

/// Every mount of devtmpfs shows the change, and one is not renamed from a
/// mount to another.
#[test]
fn every_mount_of_devtmpfs_has_the_names() {
    let mut e = Env::new();
    assert_eq!(e.on(MKDIR, "/tmp/d", [0o755, 0]), 0);
    let (none, at, kind) = (e.put(0, "none"), e.put(1, "/tmp/d"), e.put(2, "devtmpfs"));
    assert_eq!(e.call(MOUNT, [none, at, kind, 0, 0]), 0);
    let fd = e.on(OPEN, "/tmp/d/full", [1, 0]);
    assert_eq!(held(&mut e, fd).2, "/tmp/d/full");
    assert_eq!(e.two(RENAME, "/tmp/d/full", "/dev/x"), EXDEV);
    assert_eq!(e.two(RENAME, "/dev/full", "/tmp/d/x"), EXDEV);
    assert_eq!(e.two(LINK, "/dev/full", "/tmp/d/x"), EXDEV);
    assert_eq!(e.two(RENAME, "/tmp/d/full", "/tmp/d/x"), 0);
    assert_eq!(node(&mut e, "/dev/full"), Err(ENOENT));
    assert_eq!(node(&mut e, "/dev/x"), Ok((FULL, 1)));
    assert_eq!(written(&mut e, "/tmp/d/x"), ENOSPC);
    assert_eq!(held(&mut e, fd).2, "/tmp/d/x");
    assert_eq!(e.two(LINK, "/tmp/d/x", "/tmp/d/y"), 0);
    assert_eq!(node(&mut e, "/dev/y"), Ok((FULL, 2)));
    assert_eq!(e.on(UNLINK, "/dev/x", [0, 0]), 0);
    assert_eq!(e.stat("/tmp/d/x"), ENOENT);
    assert_eq!(held(&mut e, fd), (FULL, 1, "/tmp/d/x (deleted)".into()));
}

/// A node something is mounted on stays, and one mounted elsewhere is still
/// there once its name is gone.
#[test]
fn mounts_of_nodes() {
    let mut e = Env::new();
    e.make("/tmp/file");
    e.make("/tmp/null");
    let mut bind = |from: &str, at: &str| {
        let (from, at) = (e.put(0, from), e.put(1, at));
        assert_eq!(e.call(MOUNT, [from, at, 0, MS_BIND, 0]), 0);
    };
    bind("/dev/full", "/tmp/file");
    bind("/dev/null", "/tmp/null");
    assert_eq!(e.on(MKDIR, "/tmp/d", [0o755, 0]), 0);
    for (from, at) in [("/dev", "/tmp/d"), ("/tmp/null", "/tmp/d/zero")] {
        let (from, at) = (e.put(0, from), e.put(1, at));
        assert_eq!(e.call(MOUNT, [from, at, 0, MS_BIND, 0]), 0);
    }
    assert_eq!(e.on(UNLINK, "/tmp/d/zero", [0, 0]), EBUSY);
    assert_eq!(e.two(RENAME, "/tmp/d/zero", "/tmp/d/x"), EBUSY);
    assert_eq!(e.two(RENAME, "/tmp/d/random", "/tmp/d/zero"), EBUSY);
    let root = |e: &mut Env| {
        let fd = e.on(OPEN, "/proc/self/mountinfo", [0, 0]);
        let n = e.call(READ, [fd as u64, OUT, 0x1000, 0, 0]);
        let mut all = vec![0; usize::try_from(n).unwrap()];
        e.m.read(GuestAddr(OUT), &mut all).unwrap();
        let all = String::from_utf8(all).unwrap();
        let line = all
            .lines()
            .find(|line| line.contains(" /tmp/file "))
            .unwrap();
        line.split(' ').nth(3).unwrap().to_owned()
    };
    assert_eq!(root(&mut e), "/full");
    assert_eq!(e.two(RENAME, "/dev/full", "/dev/x"), 0);
    assert_eq!(root(&mut e), "/x");
    assert_eq!(e.on(UNLINK, "/dev/x", [0, 0]), 0);
    assert_eq!(root(&mut e), "/x//deleted");
    assert_eq!(node(&mut e, "/tmp/file"), Ok((FULL, 0)));
    assert_eq!(written(&mut e, "/tmp/file"), ENOSPC);
}

/// A mount of a node found on another mount of devtmpfs keeps the node when
/// it loses its name, as one of the kernel's own `/dev` does.
#[test]
fn a_mount_of_a_node_elsewhere_keeps_it() {
    let mut e = Env::new();
    assert_eq!(e.on(MKDIR, "/tmp/d", [0o755, 0]), 0);
    e.make("/tmp/file");
    e.make("/tmp/again");
    let (none, at, kind) = (e.put(0, "none"), e.put(1, "/tmp/d"), e.put(2, "devtmpfs"));
    assert_eq!(e.call(MOUNT, [none, at, kind, 0, 0]), 0);
    for (from, at) in [("/tmp/d/full", "/tmp/file"), ("/tmp/file", "/tmp/again")] {
        let (from, at) = (e.put(0, from), e.put(1, at));
        assert_eq!(e.call(MOUNT, [from, at, 0, MS_BIND, 0]), 0);
    }
    let from = e.put(0, "/tmp/d/full");
    let tree = e.call(OPEN_TREE, [FDCWD, from, OPEN_TREE_CLONE, 0, 0]);
    assert!(tree >= 0);
    assert_eq!(e.two(RENAME, "/dev/full", "/dev/x"), 0);
    assert_eq!(node(&mut e, "/tmp/file"), Ok((FULL, 1)));
    assert_eq!(e.on(UNLINK, "/dev/x", [0, 0]), 0);
    for path in ["/tmp/file", "/tmp/again"] {
        assert_eq!(node(&mut e, path), Ok((FULL, 0)), "{path}");
        assert_eq!(written(&mut e, path), ENOSPC);
    }
    let empty = e.put(0, "");
    let stat = [tree as u64, empty, OUT, AT_EMPTY_PATH, 0];
    assert_eq!(e.call(NEWFSTATAT, stat), 0);
    assert_eq!(shown(&e), (FULL, 0));
}

/// Under a root of its own, a process changes the names of the devtmpfs
/// mounted there, and finds the nodes through a link to it.
#[test]
fn names_under_another_root() {
    let mut e = Env::new();
    assert_eq!(e.on(MKDIR, "/tmp/r", [0o755, 0]), 0);
    assert_eq!(e.on(MKDIR, "/tmp/r/dev", [0o755, 0]), 0);
    let (from, at) = (e.put(0, "/dev"), e.put(1, "/tmp/r/dev"));
    assert_eq!(e.call(MOUNT, [from, at, 0, MS_BIND, 0]), 0);
    assert_eq!(e.two(SYMLINK, "/dev", "/tmp/r/ld"), 0);
    assert_eq!(e.on(CHROOT, "/tmp/r", [0, 0]), 0);
    assert_eq!(e.two(LINK, "/dev/full", "/dev/a"), 0);
    assert_eq!(node(&mut e, "/ld/a"), Ok((FULL, 2)));
    assert_eq!(e.two(LINK, "/ld/full", "/ld/b"), 0);
    assert_eq!(e.two(RENAME, "/ld/b", "/ld/c"), 0);
    assert_eq!(written(&mut e, "/dev/c"), ENOSPC);
    assert_eq!(e.on(UNLINK, "/ld/full", [0, 0]), 0);
    assert_eq!(node(&mut e, "/dev/full"), Err(ENOENT));
    assert_eq!(e.two(RENAME, "/dev/c", "/dev/full"), 0);
    assert_eq!(node(&mut e, "/ld/full"), Ok((FULL, 2)));
}

/// A link into `/dev` leads to a node as its path does, once names have
/// changed too.
#[test]
fn nodes_through_a_link() {
    let mut e = Env::new();
    assert_eq!(e.two(SYMLINK, "/dev", "/tmp/ld"), 0);
    let truncated = |e: &mut Env| {
        [
            e.on(TRUNCATE, "/dev/full", [0, 0]),
            e.on(TRUNCATE, "/tmp/ld/full", [0, 0]),
        ]
    };
    let before = truncated(&mut e);
    assert_eq!(before[0], before[1]);
    assert_eq!(e.two(RENAME, "/tmp/ld/full", "/tmp/ld/x"), 0);
    assert_eq!(e.two(RENAME, "/dev/x", "/dev/full"), 0);
    assert_eq!(truncated(&mut e), before);
    assert_eq!(written(&mut e, "/tmp/ld/full"), ENOSPC);
}

/// A user who may not write `/dev` changes no name there; with
/// `fs.protected_hardlinks` set, linking a device it does not own is
/// refused first.
#[test]
fn only_root_changes_the_names() {
    for (protected, linked) in [("0", EACCES), ("1", EPERM)] {
        let mut e = Env::new();
        let fd = e.on(OPEN, "/proc/sys/fs/protected_hardlinks", [1, 0]);
        let value = e.put(0, protected);
        assert_eq!(e.call(WRITE, [fd as u64, value, 1, 0, 0]), 1);
        assert_eq!(e.call(SETUID, [1000, 0, 0, 0, 0]), 0);
        assert_eq!(e.on(UNLINK, "/dev/full", [0, 0]), EACCES);
        assert_eq!(e.two(RENAME, "/dev/full", "/dev/x"), EACCES);
        assert_eq!(e.two(LINK, "/dev/full", "/dev/x"), linked);
        assert_eq!(node(&mut e, "/dev/full"), Ok((FULL, 1)));
    }
}
