//! The POSIX message queues' file system mounted away from `/dev/mqueue`.
//! The expected results are Linux 7.4's.
#![allow(clippy::unwrap_used, clippy::panic)]
use crate::nosymfollow_tests::Env;
use paludarium_types::GuestAddr;

const OUT: u64 = 0x60_4000;
const FDCWD: u64 = -100_i64 as u64;
const READ: u64 = 0;
const OPEN: u64 = 2;
const CLOSE: u64 = 3;
const FSTAT: u64 = 5;
const RENAME: u64 = 82;
const MKDIR: u64 = 83;
const LINK: u64 = 86;
const UNLINK: u64 = 87;
const SYMLINK: u64 = 88;
const READLINK: u64 = 89;
const CHMOD: u64 = 90;
const SETUID: u64 = 105;
const STATFS: u64 = 137;
const MOUNT: u64 = 165;
const UMOUNT: u64 = 166;
const GETDENTS64: u64 = 217;
const MQ_OPEN: u64 = 240;
const MQ_UNLINK: u64 = 241;
const UNSHARE: u64 = 272;
const MOVE_MOUNT: u64 = 429;
const FSOPEN: u64 = 430;
const FSCONFIG: u64 = 431;
const FSMOUNT: u64 = 432;

const NEWIPC: u64 = 0x0800_0000;
const NEWNS: u64 = 0x0002_0000;
const NEWUSER: u64 = 0x1000_0000;
const RDWR: u64 = 2;
const CREAT: u64 = 0o102;
const MS_RDONLY: u64 = 1;
const MNT_DETACH: u64 = 2;

const EPERM: i64 = -1;
const ENOENT: i64 = -2;
const EACCES: i64 = -13;
const EBUSY: i64 = -16;
const EEXIST: i64 = -17;
const EXDEV: i64 = -18;
const ENOTDIR: i64 = -20;
const EINVAL: i64 = -22;
const EROFS: i64 = -30;

fn mounted(e: &mut Env, at: &str, flags: u64) -> i64 {
    let (none, at, kind) = (e.put(0, "none"), e.put(1, at), e.put(2, "mqueue"));
    e.call(MOUNT, [none, at, kind, flags, 0])
}
fn queue(e: &mut Env, name: &str, flags: u64) -> i64 {
    e.on(MQ_OPEN, name, [flags, 0o644])
}
/// An open that leaves its descriptor open, or the error.
fn open(e: &mut Env, path: &str, flags: u64) -> i64 {
    e.on(OPEN, path, [flags, 0o600])
}
/// The device, inode, link count and size of the `stat` at `OUT`.
fn shown(e: &Env) -> (u64, u64, u64, u64) {
    let word = |at| e.m.read_u64(GuestAddr(OUT + at)).unwrap();
    (word(0), word(8), word(16), word(48))
}
fn file(e: &mut Env, path: &str) -> (u64, u64, u64, u64) {
    assert_eq!(e.stat(path), 0, "{path}");
    shown(e)
}
fn held(e: &mut Env, fd: i64) -> (u64, u64, u64, u64) {
    assert_eq!(e.call(FSTAT, [fd as u64, OUT, 0, 0, 0]), 0);
    shown(e)
}
fn name(e: &mut Env, fd: i64) -> String {
    let n = e.on(READLINK, &format!("/proc/self/fd/{fd}"), [OUT, 256]);
    let mut name = vec![0; usize::try_from(n).unwrap()];
    e.m.read(GuestAddr(OUT), &mut name).unwrap();
    String::from_utf8(name).unwrap()
}
/// The names in the directory `path`, but `.` and `..`.
fn listed(e: &mut Env, path: &str) -> Vec<String> {
    let fd = e.on(OPEN, path, [0o200_000, 0]);
    assert!(fd >= 0, "{path}: {fd}");
    let n = e.call(GETDENTS64, [fd as u64, OUT, 0x1000, 0, 0]);
    let mut bytes = vec![0; usize::try_from(n).unwrap()];
    e.m.read(GuestAddr(OUT), &mut bytes).unwrap();
    assert_eq!(e.call(CLOSE, [fd as u64, 0, 0, 0, 0]), 0);
    let (mut names, mut at) = (Vec::new(), 0);
    while at < bytes.len() {
        let long = usize::from(u16::from_le_bytes([bytes[at + 16], bytes[at + 17]]));
        let name: Vec<u8> = (bytes[at + 19..at + long].iter())
            .copied()
            .take_while(|&b| b != 0)
            .collect();
        names.push(String::from_utf8(name).unwrap());
        at += long;
    }
    names.retain(|name| name != "." && name != "..");
    names
}
/// The root, options and rest of the lines of mountinfo for the mounts at
/// `place`.
fn mountinfo(e: &mut Env, place: &str) -> Vec<String> {
    let fd = open(e, "/proc/self/mountinfo", 0);
    let mut text = Vec::new();
    loop {
        let n = e.call(READ, [fd as u64, OUT, 0x1000, 0, 0]);
        if n <= 0 {
            break;
        }
        let mut part = vec![0; n as usize];
        e.m.read(GuestAddr(OUT), &mut part).unwrap();
        text.extend(part);
    }
    assert_eq!(e.call(CLOSE, [fd as u64, 0, 0, 0, 0]), 0);
    let text = String::from_utf8(text).unwrap();
    let of = |line: &str| {
        let words: Vec<&str> = line.split(' ').collect();
        let dash = words.iter().position(|&word| word == "-")?;
        (words[4] == place).then(|| {
            [&[words[3], words[5]], &words[dash + 1..]]
                .concat()
                .join(" ")
        })
    };
    text.lines().filter_map(of).collect()
}
/// A thread in an IPC namespace of its own, with the directories `q`, `q2`
/// and `ro` in `/tmp/m`, its queues' file system on the first and the queue
/// `one` there.
fn env() -> Env {
    let mut e = Env::new();
    assert_eq!(e.call(UNSHARE, [NEWIPC, 0, 0, 0, 0]), 0);
    for at in ["/tmp/m/q", "/tmp/m/q2", "/tmp/m/ro"] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    assert_eq!(mounted(&mut e, "/tmp/m/q", 0), 0);
    let one = queue(&mut e, "one", CREAT);
    assert!(one >= 0);
    e
}

#[test]
fn a_mount_shows_the_namespaces_queues() {
    let mut e = env();
    let root = file(&mut e, "/tmp/m/q");
    assert_eq!((root.2, root.3), (2, 60));
    assert_eq!(listed(&mut e, "/tmp/m/q"), ["one"]);
    assert_eq!(
        mountinfo(&mut e, "/tmp/m/q"),
        ["/ rw,relatime mqueue none rw"]
    );
    // The first namespace's is another file system.
    assert_eq!(listed(&mut e, "/dev/mqueue"), [""; 0]);
    assert_ne!(file(&mut e, "/dev/mqueue").0, root.0);

    let (named, fd) = (
        queue(&mut e, "one", RDWR),
        open(&mut e, "/tmp/m/q/one", RDWR),
    );
    assert_eq!(held(&mut e, named), held(&mut e, fd));
    assert_eq!(held(&mut e, fd).0, root.0);
    assert_eq!(name(&mut e, named), "/one");
    assert_eq!(name(&mut e, fd), "/tmp/m/q/one");
    assert!(open(&mut e, "/tmp/m/q/two", CREAT) >= 0);
    assert!(queue(&mut e, "two", RDWR) >= 0);

    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), 0);
    assert_eq!(listed(&mut e, "/tmp/m/q2"), ["one", "two"]);
    assert_eq!(file(&mut e, "/tmp/m/q2"), file(&mut e, "/tmp/m/q"));
    assert_eq!(e.on(CHMOD, "/tmp/m/q2", [0o755, 0]), 0);
    assert_eq!(file(&mut e, "/tmp/m/q").0, root.0);
    assert_eq!(e.on(STATFS, "/tmp/m/q/one", [OUT, 0]), 0);
    assert_eq!(e.m.read_u64(GuestAddr(OUT)).unwrap(), 0x1980_0202);
}

#[test]
fn the_first_namespaces_is_the_one_on_dev_mqueue() {
    let mut e = Env::new();
    assert_eq!(e.on(MKDIR, "/tmp/m/q", [0o755, 0]), 0);
    assert_eq!(mounted(&mut e, "/tmp/m/q", 0), 0);
    let fd = open(&mut e, "/tmp/m/q/one", CREAT);
    assert_eq!(name(&mut e, fd), "/tmp/m/q/one");
    assert_eq!(listed(&mut e, "/dev/mqueue"), ["one"]);
    assert_eq!(file(&mut e, "/dev/mqueue"), file(&mut e, "/tmp/m/q"));
    assert_eq!(e.two(RENAME, "/tmp/m/q/one", "/dev/mqueue/one"), EXDEV);
    assert_eq!(e.two(LINK, "/tmp/m/q/one", "/dev/mqueue/two"), EXDEV);
    // Through a symbolic link.
    assert_eq!(e.two(SYMLINK, "/dev/mqueue", "/tmp/m/link"), 0);
    assert!(open(&mut e, "/tmp/m/link/one", RDWR) >= 0);
    assert!(open(&mut e, "/tmp/m/link/two", CREAT) >= 0);
    assert_eq!(listed(&mut e, "/tmp/m/q"), ["one", "two"]);
    assert_eq!(e.on(UNLINK, "/tmp/m/link/two", [0, 0]), 0);
    assert_eq!(e.on(UNLINK, "/tmp/m/link/two", [0, 0]), ENOENT);
}

#[test]
fn names_on_a_mount() {
    let mut e = env();
    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), 0);
    for (n, old, new, expected) in [
        (LINK, "/tmp/m/q/one", "/tmp/m/q/two", EPERM),
        (LINK, "/tmp/m/q/one", "/tmp/m/q/one", EEXIST),
        (LINK, "/tmp/m/q/one", "/tmp/m/q2/two", EXDEV),
        (LINK, "/tmp/m/q/one", "/tmp/m/two", EXDEV),
        (LINK, "/tmp/m/f", "/tmp/m/q/two", EXDEV),
        (RENAME, "/tmp/m/q/one", "/tmp/m/q/two", EPERM),
        (RENAME, "/tmp/m/q/one", "/tmp/m/q/one", 0),
        (RENAME, "/tmp/m/q/one", "/tmp/m/q2/one", EXDEV),
        (RENAME, "/tmp/m/q/one", "/tmp/m/two", EXDEV),
        (RENAME, "/tmp/m/f", "/tmp/m/q/two", EXDEV),
        (SYMLINK, "x", "/tmp/m/q/link", EPERM),
        (SYMLINK, "x", "/tmp/m/q/one", EEXIST),
    ] {
        assert_eq!(e.two(n, old, new), expected, "{n} {old} {new}");
    }
    assert_eq!(e.on(MKDIR, "/tmp/m/q/dir", [0o755, 0]), EPERM);
    assert_eq!(e.on(MKDIR, "/tmp/m/q", [0o755, 0]), EEXIST);
    assert_eq!(e.on(UNLINK, "/tmp/m/q2/one", [0, 0]), 0);
    assert_eq!(e.on(MQ_UNLINK, "one", [0, 0]), ENOENT);
    assert_eq!(e.stat("/tmp/m/q/one"), ENOENT);
    // Through a symbolic link.
    assert_eq!(e.two(SYMLINK, "q", "/tmp/m/link"), 0);
    assert!(open(&mut e, "/tmp/m/link/two", CREAT) >= 0);
    assert!(queue(&mut e, "two", RDWR) >= 0);
    assert_eq!(e.on(UNLINK, "/tmp/m/link/two", [0, 0]), 0);
}

#[test]
fn a_read_only_mount() {
    let mut e = env();
    assert_eq!(mounted(&mut e, "/tmp/m/ro", MS_RDONLY), 0);
    assert_eq!(e.open("/tmp/m/ro/two", CREAT), EROFS);
    assert_eq!(e.open("/tmp/m/ro/one", 0), 0);
    assert_eq!(e.open("/tmp/m/ro/one", RDWR), EROFS);
    assert_eq!(e.on(UNLINK, "/tmp/m/ro/one", [0, 0]), EROFS);
    assert_eq!(e.on(MKDIR, "/tmp/m/ro/one", [0o755, 0]), EEXIST);
    assert_eq!(e.on(MKDIR, "/tmp/m/ro/two", [0o755, 0]), EROFS);
    assert_eq!(e.two(RENAME, "/tmp/m/ro/one", "/tmp/m/ro/two"), EROFS);
    assert_eq!(e.on(CHMOD, "/tmp/m/ro/one", [0o600, 0]), EROFS);
    assert!(queue(&mut e, "two", CREAT) >= 0);
    assert_eq!(e.on(UMOUNT, "/tmp/m/ro", [0, 0]), 0);
}

#[test]
fn a_mount_of_one_queue_outlives_its_name() {
    let mut e = env();
    assert_eq!(e.bind("/tmp/m/q/one", "/tmp/m/f"), 0);
    assert_eq!(
        mountinfo(&mut e, "/tmp/m/f"),
        ["/one rw,relatime mqueue none rw"]
    );
    let there = file(&mut e, "/tmp/m/q/one");
    let fd = open(&mut e, "/tmp/m/f", RDWR);
    assert_eq!(held(&mut e, fd), there);
    assert_eq!(name(&mut e, fd), "/tmp/m/f");
    assert_eq!(e.on(UNLINK, "/tmp/m/f", [0, 0]), EBUSY);
    assert_eq!(e.on(UNLINK, "/tmp/m/q/one", [0, 0]), 0);
    let gone = (there.0, there.1, 0, there.3);
    assert_eq!(file(&mut e, "/tmp/m/f"), gone);
    assert_eq!(name(&mut e, fd), "/tmp/m/f (deleted)");
    assert_eq!(
        mountinfo(&mut e, "/tmp/m/f"),
        ["/one//deleted rw,relatime mqueue none rw"]
    );
    // A new queue of the name is another one.
    assert!(queue(&mut e, "one", CREAT) >= 0);
    assert_eq!(file(&mut e, "/tmp/m/f"), gone);
    assert_ne!(file(&mut e, "/tmp/m/q/one").1, there.1);
    assert_eq!(e.open("/tmp/m/f", RDWR), 0);
    assert_eq!(e.on(UMOUNT, "/tmp/m/f", [0, 0]), EBUSY);
    assert_eq!(e.on(UMOUNT, "/tmp/m/f", [MNT_DETACH, 0]), 0);
}

#[test]
fn a_file_system_outlives_its_namespace() {
    let mut e = env();
    let own = file(&mut e, "/tmp/m/q").0;
    assert_eq!(e.call(UNSHARE, [NEWIPC, 0, 0, 0, 0]), 0);
    assert_eq!(listed(&mut e, "/tmp/m/q"), ["one"]);
    assert_eq!(queue(&mut e, "one", RDWR), ENOENT);
    assert!(open(&mut e, "/tmp/m/q/one", RDWR) >= 0);
    assert_eq!(e.open("/tmp/m/q/two", CREAT), EACCES);
    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), 0);
    assert_eq!(listed(&mut e, "/tmp/m/q2"), [""; 0]);
    assert_ne!(file(&mut e, "/tmp/m/q2").0, own);
    assert_eq!(e.two(RENAME, "/tmp/m/q/one", "/tmp/m/q2/one"), EXDEV);
    assert_eq!(e.on(UNLINK, "/tmp/m/q/one", [0, 0]), 0);
}

#[test]
fn who_may_mount_it_and_where() {
    let mut e = env();
    let size = e.put(3, "size=1");
    let (at, kind) = (e.put(1, "/tmp/m/q2"), e.put(2, "mqueue"));
    assert_eq!(e.call(MOUNT, [0, at, kind, 0, size]), EINVAL);
    assert_eq!(mounted(&mut e, "/tmp/m/f", 0), ENOTDIR);
    // The namespace's own over the first one's.
    assert_eq!(mounted(&mut e, "/dev/mqueue", 0), 0);
    assert_eq!(listed(&mut e, "/dev/mqueue"), ["one"]);
    assert_eq!(e.open("/dev/mqueue/one", RDWR), 0);
    assert_eq!(e.on(UMOUNT, "/dev/mqueue", [0, 0]), 0);
    assert_eq!(listed(&mut e, "/dev/mqueue"), [""; 0]);

    assert_eq!(e.call(SETUID, [65534, 0, 0, 0, 0]), 0);
    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), EPERM);
    assert_eq!(e.call(UNSHARE, [NEWUSER | NEWNS, 0, 0, 0, 0]), 0);
    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), EPERM);
    assert_eq!(e.call(UNSHARE, [NEWIPC, 0, 0, 0, 0]), 0);
    assert_eq!(mounted(&mut e, "/tmp/m/q2", 0), 0);
    assert_eq!(listed(&mut e, "/tmp/m/q2"), [""; 0]);
}

#[test]
fn a_file_system_context() {
    let mut e = env();
    let fd = e.on(FSOPEN, "mqueue", [0, 0]);
    assert!(fd >= 0);
    let fd = fd as u64;
    let (size, one) = (e.put(0, "size"), e.put(1, "1"));
    assert_eq!(e.call(FSCONFIG, [fd, 1, size, one, 0]), EINVAL);
    let (key, value) = (e.put(0, "source"), e.put(1, "queues"));
    assert_eq!(e.call(FSCONFIG, [fd, 1, key, value, 0]), 0);
    assert_eq!(e.call(FSCONFIG, [fd, 6, 0, 0, 0]), 0);
    let tree = e.call(FSMOUNT, [fd, 0, 0, 0, 0]);
    assert!(tree >= 0);
    let (empty, at) = (e.put(0, ""), e.put(1, "/tmp/m/q2"));
    assert_eq!(e.call(MOVE_MOUNT, [tree as u64, empty, FDCWD, at, 4]), 0);
    assert_eq!(listed(&mut e, "/tmp/m/q2"), ["one"]);
    assert_eq!(
        mountinfo(&mut e, "/tmp/m/q2"),
        ["/ rw,relatime mqueue queues rw"]
    );
}
