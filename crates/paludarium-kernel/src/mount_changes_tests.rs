//! Changes to files while the mounts of the namespace change too: each is made
//! on the mount that allows it, or refused.
#![allow(clippy::unwrap_used)]
use crate::nosymfollow_tests::Env;
use crate::page_cache::{BEFORE_WRITER, BETWEEN_STEPS};
use paludarium_types::{Errno, GuestAddr};
use paludarium_vfs::{FileSystem, Route, mount_flags};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const OPEN: u64 = 2;
const CLOSE: u64 = 3;
const SOCKET: u64 = 41;
const BIND: u64 = 49;
const FORK: u64 = 57;
const TRUNCATE: u64 = 76;
const RENAME: u64 = 82;
const MKDIR: u64 = 83;
const RMDIR: u64 = 84;
const CREAT: u64 = 85;
const LINK: u64 = 86;
const UNLINK: u64 = 87;
const SYMLINK: u64 = 88;
const CHMOD: u64 = 90;
const FCHMOD: u64 = 91;
const CHOWN: u64 = 92;
const FCHOWN: u64 = 93;
const LCHOWN: u64 = 94;
const MKNOD: u64 = 133;
const UMOUNT2: u64 = 166;
const SETXATTR: u64 = 188;
const FSETXATTR: u64 = 190;
const REMOVEXATTR: u64 = 197;
const UTIMENSAT: u64 = 280;
const FILE_SETATTR: u64 = 469;
const HERE: u64 = -100i64 as u64;
const MS_RDONLY: u64 = 1;
const MS_REMOUNT: u64 = 32;
const MS_BIND: u64 = 4096;
const MNT_DETACH: u64 = 2;
const O_TMPFILE: u64 = 0o20200000;

type Call = fn(&mut Env) -> i64;
/// `then` of a descriptor `path` is opened with, or what the open gave.
fn with(e: &mut Env, path: &str, flags: u64, then: impl FnOnce(&mut Env, u64) -> i64) -> i64 {
    let fd = e.on(OPEN, path, [flags, 0o600]);
    let Ok(open) = u64::try_from(fd) else {
        return fd;
    };
    let out = then(e, open);
    e.call(CLOSE, [open, 0, 0, 0, 0]);
    out
}
/// The calls that change a file or a name in `/tmp/m`, in an order in which
/// each may be made again after the last.
const CALLS: [(&str, Call); 28] = [
    ("mkdir", |e| e.on(MKDIR, "/tmp/m/n1", [0o755, 0])),
    ("rmdir", |e| e.on(RMDIR, "/tmp/m/n1", [0, 0])),
    ("mknod", |e| e.on(MKNOD, "/tmp/m/n2", [0o100_600, 0])),
    ("unlink", |e| e.on(UNLINK, "/tmp/m/n2", [0, 0])),
    ("mkfifo", |e| e.on(MKNOD, "/tmp/m/n3", [0o010_600, 0])),
    ("unlink a FIFO", |e| e.on(UNLINK, "/tmp/m/n3", [0, 0])),
    ("symlink", |e| e.two(SYMLINK, "f", "/tmp/m/n4")),
    ("unlink a link", |e| e.on(UNLINK, "/tmp/m/n4", [0, 0])),
    ("link", |e| e.two(LINK, "/tmp/m/f", "/tmp/m/n5")),
    ("rename", |e| e.two(RENAME, "/tmp/m/n5", "/tmp/m/n6")),
    ("unlink the new name", |e| e.on(UNLINK, "/tmp/m/n6", [0, 0])),
    ("creat", |e| with(e, "/tmp/m/n7", 0o1101, |_, _| 0)),
    ("creat again", |e| {
        let fd = e.on(CREAT, "/tmp/m/n7", [0o600, 0]);
        u64::try_from(fd).map_or(fd, |fd| e.call(CLOSE, [fd, 0, 0, 0, 0]))
    }),
    ("unlink the file", |e| e.on(UNLINK, "/tmp/m/n7", [0, 0])),
    ("bind a socket", |e| {
        let socket = e.call(SOCKET, [1, 2, 0, 0, 0]) as u64;
        let at = e.put(3, "\u{1}\0/tmp/m/n8");
        let out = e.call(BIND, [socket, at, 13, 0, 0]);
        e.call(CLOSE, [socket, 0, 0, 0, 0]);
        out
    }),
    ("unlink the socket", |e| e.on(UNLINK, "/tmp/m/n8", [0, 0])),
    ("tmpfile", |e| with(e, "/tmp/m", O_TMPFILE | 1, |_, _| 0)),
    ("truncate", |e| e.on(TRUNCATE, "/tmp/m/f", [1, 0])),
    ("open to empty", |e| with(e, "/tmp/m/f", 0o1000, |_, _| 0)),
    ("chmod", |e| e.on(CHMOD, "/tmp/m/f", [0o711, 0])),
    ("chown", |e| e.on(CHOWN, "/tmp/m/f", [7, 7])),
    ("lchown", |e| e.on(LCHOWN, "/tmp/m/l", [7, 7])),
    ("utimensat", |e| {
        let at = e.put(0, "/tmp/m/f");
        e.call(UTIMENSAT, [HERE, at, 0, 0, 0])
    }),
    ("setxattr", |e| {
        let (at, name) = (e.put(0, "/tmp/m/f"), e.put(1, "user.a"));
        e.call(SETXATTR, [at, name, name, 1, 0])
    }),
    ("removexattr", |e| e.two(REMOVEXATTR, "/tmp/m/f", "user.a")),
    ("file_setattr", |e| {
        let (at, attr) = (e.put(0, "/tmp/m/f"), e.put(4, "\u{40}\0\0\0\0\0\0\0"));
        e.call(FILE_SETATTR, [HERE, at, attr, 24, 0])
    }),
    ("by a descriptor", |e| {
        with(e, "/tmp/m/f", 0, |e, fd| {
            let name = e.put(1, "user.b");
            let calls = [
                e.call(FCHMOD, [fd, 0o722, 0, 0, 0]),
                e.call(FCHOWN, [fd, 8, 8, 0, 0]),
                e.call(FSETXATTR, [fd, name, name, 1, 0]),
                e.call(UTIMENSAT, [fd, 0, 0, 0, 0]),
            ];
            assert!(calls.iter().all(|c| *c == calls[0]), "{calls:?}");
            calls[0]
        })
    }),
    ("a new name in d", |e| {
        match e.on(MKDIR, "/tmp/m/d/n", [0o755, 0]) {
            // One the mount went away from before it was removed is there yet.
            0 | -17 => e.on(RMDIR, "/tmp/m/d/n", [0, 0]),
            error => error,
        }
    }),
];

/// All that a change could leave in `/tmp/m`.
fn shown(e: &Env) -> Vec<String> {
    let fs = e.k.files.fs();
    let mut all = Vec::new();
    for dir in ["/tmp/m", "/tmp/m/d"] {
        for entry in fs.read_dir(&Route::from_root(dir)).unwrap() {
            let path = [dir.as_bytes(), b"/", &entry.name].concat();
            let route = Route::from_root(path);
            let stat = fs.metadata(&route, false).unwrap();
            let mut kept = String::new();
            let _ = fs.with_xattrs(&route, false, &mut |map| kept += &format!("{map:?}"));
            let _ = fs.with_attributes(&route, false, &mut |f| kept += &format!("{f:x}"));
            let name = String::from_utf8_lossy(route.shown()).into_owned();
            all.push(format!("{name} {stat:?} {kept}"));
        }
        let itself = fs.metadata(&Route::from_root(dir), false).unwrap();
        all.push(format!("{dir} {itself:?}"));
    }
    all.sort();
    all
}

/// Ends the other thread also where a check here panics, as the scope waits
/// for it.
struct Ends<'a>(&'a AtomicBool);
impl Drop for Ends<'_> {
    fn drop(&mut self) {
        self.0.store(true, Ordering::Relaxed);
    }
}

#[test]
fn changes_are_made_on_the_mount_that_allows_them() {
    let mut e = Env::new();
    // The same names on a mount that may be written to.
    assert_eq!(e.on(MKDIR, "/tmp/w", [0o755, 0]), 0);
    e.make("/tmp/w/f");
    assert_eq!(e.on(MKDIR, "/tmp/w/d", [0o755, 0]), 0);
    assert_eq!(e.two(SYMLINK, "f", "/tmp/w/l"), 0);
    assert_eq!(e.on(TRUNCATE, "/tmp/m/f", [3, 0]), 0);
    assert_eq!(e.mount("/tmp/m", MS_REMOUNT | MS_BIND | MS_RDONLY), 0);
    let before = shown(&e);
    let on = |e: &Env| {
        let held = e.k.files.fs().held_mount(&Route::from_root("/tmp/m"), true);
        held.unwrap().unique()
    };
    let own = on(&e);
    for (name, call) in CALLS {
        assert!(call(&mut e) < 0, "{name}");
    }
    assert_eq!(shown(&e), before);
    assert_eq!(e.bind("/tmp/w", "/tmp/m"), 0);
    for (name, call) in CALLS {
        assert_eq!(call(&mut e), 0, "{name}");
    }

    assert!(e.call(FORK, [0; 5]) > 0);
    let (mut k, t) = e.k.take_child().unwrap();
    let m = k.take_spawn_memory().unwrap();
    let mut child = Env { k, t, m };
    let done = &AtomicBool::new(false);
    let end = Instant::now() + Duration::from_secs(2);
    let mut counts = [[0u32; 2]; CALLS.len()];
    std::thread::scope(|scope| {
        let _ends = Ends(done);
        scope.spawn(|| {
            while !done.load(Ordering::Relaxed) {
                child.on(UMOUNT2, "/tmp/m", [MNT_DETACH, 0]);
                child.bind("/tmp/w", "/tmp/m");
            }
        });
        while Instant::now() < end {
            for (count, (_, call)) in counts.iter_mut().zip(CALLS) {
                count[usize::from(call(&mut e) < 0)] += 1;
            }
        }
    });
    let [made, refused] = [0, 1].map(|i| counts.iter().map(|c| c[i]).sum::<u32>());
    assert!(made > 0 && refused > 0, "{made} made, {refused} refused");
    while on(&e) != own {
        assert_eq!(e.on(UMOUNT2, "/tmp/m", [MNT_DETACH, 0]), 0);
    }
    assert_eq!(shown(&e), before);
}

type Told = Arc<Mutex<Option<Result<(), Errno>>>>;
/// Another thread's change of the flags of the mount at `at`, and what it got.
fn remount(e: &Env, at: &str, flags: u32) -> (Box<dyn FnOnce()>, Told) {
    let ns = e.k.files.namespaced();
    let id = ns.mount_id(at.as_bytes());
    let told = Told::default();
    let tell = Arc::clone(&told);
    let run = move || {
        let other = std::thread::spawn(move || ns.reconfigure_mount(id, flags));
        *tell.lock().unwrap() = Some(other.join().unwrap());
    };
    (Box::new(run), told)
}
/// One that makes it read-only between two steps of this thread's next change.
fn read_only_between(e: &Env, at: &str) -> Told {
    let (run, told) = remount(e, at, mount_flags::READONLY);
    BETWEEN_STEPS.with(|between| *between.borrow_mut() = Some(run));
    told
}
const EBUSY: Option<Result<(), Errno>> = Some(Err(Errno(16)));

/// A new file is its maker's own whenever a remount read-only comes.
#[test]
fn a_new_file_is_its_makers_on_a_mount_that_stays_writable() {
    const SETFSUID: u64 = 122;
    let calls: [(&str, Call); 6] = [
        ("mkdir", |e| e.on(MKDIR, "/tmp/m/new", [0o755, 0])),
        ("symlink", |e| e.two(SYMLINK, "to", "/tmp/m/new")),
        ("mknod", |e| e.on(MKNOD, "/tmp/m/new", [0o100_600, 0])),
        ("mkfifo", |e| e.on(MKNOD, "/tmp/m/new", [0o010_600, 0])),
        ("open", |e| e.on(OPEN, "/tmp/m/new", [0o100, 0o600]).min(0)),
        ("bind", |e| {
            let fd = e.call(SOCKET, [1, 1, 0, 0, 0]) as u64;
            let at = e.put(0, "\u{1}\0/tmp/m/new");
            e.call(BIND, [fd, at, 13, 0, 0])
        }),
    ];
    for (name, call) in calls {
        let mut e = Env::new();
        assert_eq!(e.on(CHMOD, "/tmp/m", [0o777, 0]), 0);
        assert_eq!(e.call(SETFSUID, [1000, 0, 0, 0, 0]), 0);
        let told = read_only_between(&e, "/tmp/m");
        assert_eq!(call(&mut e), 0, "{name}");
        assert_eq!(*told.lock().unwrap(), EBUSY, "{name}");
        let made =
            e.k.files
                .fs()
                .metadata(&Route::from_root("/tmp/m/new"), false);
        assert_eq!(made.unwrap().uid, 1000, "{name}");
        // It is held no longer.
        let (run, told) = remount(&e, "/tmp/m", mount_flags::READONLY);
        run();
        assert_eq!(*told.lock().unwrap(), Some(Ok(())), "{name}");
    }
}

/// A `bind` of a socket that has a name takes the file it made away again.
#[test]
fn a_second_bind_leaves_no_file() {
    let mut e = Env::new();
    let fd = e.call(SOCKET, [1, 1, 0, 0, 0]) as u64;
    let at = e.put(0, "\u{1}\0/tmp/m/one");
    assert_eq!(e.call(BIND, [fd, at, 13, 0, 0]), 0);
    let told = read_only_between(&e, "/tmp/m");
    let at = e.put(0, "\u{1}\0/tmp/m/two");
    assert_eq!(e.call(BIND, [fd, at, 13, 0, 0]), -22);
    assert_eq!(*told.lock().unwrap(), EBUSY);
    assert_eq!(e.stat("/tmp/m/two"), -2);
}

/// `chown` takes the set-user-ID bit and the capabilities with the old owner.
#[test]
fn a_new_owner_and_the_lost_rights_are_one_change() {
    let mut e = Env::new();
    assert_eq!(e.on(CHMOD, "/tmp/m/f", [0o4755, 0]), 0);
    let (at, name) = (e.put(0, "/tmp/m/f"), e.put(1, "security.capability"));
    let value = e.put(2, "\u{1}\0\0\u{2}\u{1}\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0");
    assert_eq!(e.call(SETXATTR, [at, name, value, 20, 0]), 0);
    let told = read_only_between(&e, "/tmp/m");
    assert_eq!(e.on(CHOWN, "/tmp/m/f", [7, 7]), 0);
    assert_eq!(*told.lock().unwrap(), EBUSY);
    let (fs, file) = (e.k.files.fs(), Route::from_root("/tmp/m/f"));
    let stat = fs.metadata(&file, false).unwrap();
    assert_eq!((stat.uid, stat.mode & 0o7777), (7, 0o755));
    let mut left = 0;
    fs.with_xattrs(&file, false, &mut |map| left = map.len())
        .unwrap();
    assert_eq!(left, 0);
}

/// A change by a descriptor's link asks the mount the file was opened on, also
/// while another that shows the path becomes read-only.
#[test]
fn a_change_by_a_descriptors_link_asks_its_own_mount_alone() {
    type ByLink = fn(&mut Env, &str) -> i64;
    let calls: [(&str, ByLink); 3] = [
        ("chmod", |e, link| e.on(CHMOD, link, [0o640, 0])),
        ("chown", |e, link| e.on(CHOWN, link, [7, 7])),
        ("utimensat", |e, link| {
            let link = e.put(0, link);
            e.call(UTIMENSAT, [HERE, link, 0, 0, 0])
        }),
    ];
    for (name, call) in calls {
        let mut e = Env::new();
        let fd = e.on(OPEN, "/tmp/m/f", [0, 0]);
        assert!(fd >= 0);
        assert_eq!(e.bind("/tmp/m", "/tmp/m"), 0);
        let told = read_only_between(&e, "/tmp/m");
        let link = format!("/proc/self/fd/{fd}");
        assert_eq!(call(&mut e, &link), 0, "{name}");
        assert_eq!(*told.lock().unwrap(), Some(Ok(())), "{name}");
        assert_eq!(e.on(CHMOD, "/tmp/m/f", [0o600, 0]), -30, "{name}");
    }
}

/// An open that finds the mount of a queue writable only at its second look
/// keeps it so until the queue is empty.
#[test]
fn a_queue_emptied_at_the_second_look_holds_its_mount() {
    let mut e = Env::new();
    assert_eq!(e.on(MKDIR, "/tmp/q", [0o755, 0]), 0);
    assert_eq!(e.bind("/dev/mqueue", "/tmp/q"), 0);
    let fd = e.on(OPEN, "/tmp/q/name", [0o100, 0o600]);
    assert!(fd >= 0);
    assert_eq!(e.mount("/tmp/q", MS_REMOUNT | MS_BIND | MS_RDONLY), 0);
    let (writable, first) = remount(&e, "/tmp/q", 0);
    let (read_only, second) = remount(&e, "/tmp/q", mount_flags::READONLY);
    BETWEEN_STEPS.with(|between| {
        *between.borrow_mut() = Some(Box::new(move || {
            writable();
            BEFORE_WRITER.with(|before| *before.borrow_mut() = Some(read_only));
        }));
    });
    assert!(e.on(OPEN, "/tmp/q/name", [0o1000, 0]) >= 0);
    assert_eq!(*first.lock().unwrap(), Some(Ok(())));
    assert_eq!(*second.lock().unwrap(), EBUSY);
}

/// A write on a FIFO gives it its time where the mount that end was opened on
/// is writable, whichever the FIFO was first opened on.
#[test]
fn a_fifo_takes_the_time_of_a_write_by_the_writers_mount() {
    const WRITE: u64 = 1;
    const NANOSLEEP: u64 = 35;
    const NONBLOCK: u64 = 0o4000;
    for (reader, writer, taken) in [
        ("/tmp/b/p", "/tmp/m/p", true),
        ("/tmp/m/p", "/tmp/b/p", false),
    ] {
        let mut e = Env::new();
        assert_eq!(e.on(MKNOD, "/tmp/m/p", [0o010_600, 0]), 0);
        assert_eq!(e.on(MKDIR, "/tmp/b", [0o755, 0]), 0);
        assert_eq!(e.bind("/tmp/m", "/tmp/b"), 0);
        assert_eq!(e.mount("/tmp/b", MS_REMOUNT | MS_BIND | MS_RDONLY), 0);
        assert!(e.on(OPEN, reader, [NONBLOCK, 0]) >= 0);
        let fd = u64::try_from(e.on(OPEN, writer, [1, 0])).unwrap();
        let times = |e: &Env| {
            let node =
                e.k.files
                    .fs()
                    .metadata(&Route::from_root("/tmp/m/p"), false);
            let open = e.k.files.descriptor(fd).unwrap().file.stat();
            [node.unwrap().mtime_ns, open.unwrap().mtime_ns]
        };
        let before = times(&e);
        let second = e.put(2, "");
        e.m.write(GuestAddr(second), &[1_u64.to_le_bytes(), [0; 8]].concat())
            .unwrap();
        assert_eq!(e.call(NANOSLEEP, [second, 0, 0, 0, 0]), 0);
        assert_eq!(e.call(WRITE, [fd, second, 1, 0, 0]), 1);
        let after = times(&e);
        let later = [0, 1].map(|i| after[i] > before[i]);
        assert_eq!(later, [taken; 2], "{writer}");
    }
}
