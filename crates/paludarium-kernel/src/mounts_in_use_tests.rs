//! What keeps a mount in use (`EBUSY` for `umount2`), and what keeps it or its
//! whole file system from becoming read-only. The expected results are Linux
//! 7.4's.
#![allow(clippy::unwrap_used, clippy::panic)]
use crate::nosymfollow_tests::Env;
use crate::own_mount_tests::start_up;
use paludarium_types::Errno;
use paludarium_vfs::{FileSystem as _, NamespacedFs, mount_flags};
use std::sync::{Arc, Mutex};

const WRITE: u64 = 1;
const OPEN: u64 = 2;
const CLOSE: u64 = 3;
const MMAP: u64 = 9;
const MUNMAP: u64 = 11;
const CHDIR: u64 = 80;
const RENAME: u64 = 82;
const MKDIR: u64 = 83;
const RMDIR: u64 = 84;
const LINK: u64 = 86;
const UNLINK: u64 = 87;
const SYMLINK: u64 = 88;
const MKNOD: u64 = 133;
const PIVOT_ROOT: u64 = 155;
const CHROOT: u64 = 161;
const MOUNT: u64 = 165;
const UMOUNT2: u64 = 166;
const UNSHARE: u64 = 272;
const OPENAT2: u64 = 437;
const MS_RDONLY: u64 = 1;
const MS_REMOUNT: u64 = 32;
const MS_BIND: u64 = 4096;
const MNT_DETACH: u64 = 2;
const O_PATH: u64 = 0o10000000;
const O_NOFOLLOW: u64 = 0o400000;
const O_NONBLOCK: u64 = 0o4000;
const O_TMPFILE: u64 = 0o20200000;
const EBUSY: i64 = -16;
const EROFS: i64 = -30;

fn opened(e: &mut Env, path: &str, flags: u64) -> u64 {
    let fd = e.on(OPEN, path, [flags, 0o600]);
    u64::try_from(fd).unwrap_or_else(|_| panic!("{path} {flags:o}: {fd}"))
}
fn close(e: &mut Env, fd: u64) {
    assert_eq!(e.call(CLOSE, [fd, 0, 0, 0, 0]), 0);
}
/// A remount of `at` read-only: of the mount, or with `whole` of its file
/// system.
fn read_only(e: &mut Env, at: &str, whole: bool) -> i64 {
    let at = e.put(1, at);
    let only = if whole { 0 } else { MS_BIND };
    e.call(MOUNT, [0, at, 0, MS_REMOUNT | MS_RDONLY | only, 0])
}

type Remount = fn(&NamespacedFs, u64) -> Result<(), Errno>;
/// Another thread's remount that comes once an open found the mount writable,
/// and before it holds write access to it, is through first: the open is
/// `EROFS`, and has not emptied the file.
#[test]
fn an_open_is_refused_by_a_remount_that_comes_before_it_counts() {
    let ways: [(&str, Remount); 3] = [
        ("bind", |fs, id| {
            fs.reconfigure_mount(id, mount_flags::READONLY)
        }),
        ("attributes", |fs, id| {
            fs.set_attributes(id, false, 0, mount_flags::READONLY, None)
        }),
        ("whole", |fs, id| {
            fs.reconfigure(id, true, Some(0), None, &mut |_| Ok(None))
        }),
    ];
    for (way, remount) in ways {
        for flags in [1u64, 0o1001, 0o1000] {
            for again in [false, true] {
                for memory in [true, false] {
                    let label = format!("{way} {flags:o} {again} {memory}");
                    let (mut e, _folder) = start_up("counted");
                    let (at, file) = if memory {
                        ("/tmp/m", "/tmp/m/f")
                    } else {
                        ("/data", "/data/f")
                    };
                    if memory {
                        for dir in ["/tmp", "/tmp/m"] {
                            e.on(MKDIR, dir, [0o755, 0]);
                        }
                        assert_eq!(e.mount("/tmp/m", 0), 0);
                    } else if way == "whole" {
                        // A start-up mount's file system stays writable.
                        continue;
                    }
                    let fd = opened(&mut e, file, 0o102);
                    let bytes = e.put(1, "bytes");
                    assert_eq!(e.call(WRITE, [fd, bytes, 5, 0, 0]), 5);
                    close(&mut e, fd);
                    let link = opened(&mut e, file, 0);
                    let named = format!("/proc/self/fd/{link}");
                    let ns = e.k.files.namespaced();
                    let id = ns.mount_id(at.as_bytes());
                    let done = Arc::new(Mutex::new(None));
                    let tell = Arc::clone(&done);
                    crate::page_cache::BEFORE_WRITER.with(|before| {
                        *before.borrow_mut() = Some(Box::new(move || {
                            let other = std::thread::spawn(move || remount(&ns, id));
                            *tell.lock().unwrap() = Some(other.join().unwrap());
                        }));
                    });
                    let got = e.on(OPEN, if again { &named } else { file }, [flags, 0]);
                    assert_eq!(*done.lock().unwrap(), Some(Ok(())), "{label}");
                    assert_eq!(got, EROFS, "{label}");
                    let stat = e.k.files.descriptor(link).unwrap().file.stat().unwrap();
                    assert_eq!(stat.size, 5, "{label}");
                }
            }
        }
    }
}

/// A file of a file system that has no name left is in use as long as anything
/// holds it, however that is, and keeps the file system, not a mount of it, from
/// becoming read-only.
#[test]
fn a_removed_file_in_use_keeps_its_file_system_writable() {
    const PRIVATE: u64 = 2;
    // How it is held, and whether it counts.
    let ways = [
        ("nothing", false),
        ("read", true),
        ("path", true),
        ("mapped", true),
        ("unmapped", false),
        ("another name", false),
        ("renamed over", true),
        ("folder", true),
        ("cwd", true),
        ("fifo", true),
        ("link", true),
        ("unnamed", true),
        ("named since", false),
    ];
    let mut wrong = Vec::new();
    for (way, counts) in ways {
        for whole in [false, true] {
            let mut e = Env::new();
            assert_eq!(e.on(MKDIR, "/tmp/a", [0o755, 0]), 0);
            assert_eq!(e.mount("/tmp/a", 0), 0);
            assert_eq!(e.on(MKNOD, "/tmp/a/f", [0o100644, 0]), 0);
            assert_eq!(e.on(MKNOD, "/tmp/a/fifo", [0o010644, 0]), 0);
            assert_eq!(e.on(MKDIR, "/tmp/a/d", [0o755, 0]), 0);
            assert_eq!(e.two(SYMLINK, "f", "/tmp/a/l"), 0);
            let file = "/tmp/a/f";
            let fd = match way {
                "nothing" | "cwd" => None,
                "path" => Some(opened(&mut e, file, O_PATH)),
                "folder" => Some(opened(&mut e, "/tmp/a/d", 0)),
                "fifo" => Some(opened(&mut e, "/tmp/a/fifo", O_NONBLOCK)),
                "link" => Some(opened(&mut e, "/tmp/a/l", O_PATH | O_NOFOLLOW)),
                "unnamed" | "named since" => {
                    let made = opened(&mut e, "/tmp/a", 2 | O_TMPFILE);
                    let link = format!("/proc/self/fd/{made}");
                    let again = opened(&mut e, &link, 0);
                    if way == "named since" {
                        let (from, to) = (e.put(0, &link), e.put(1, "/tmp/a/new"));
                        let here = (-100i64) as u64;
                        assert_eq!(e.call(265, [here, from, here, to, 0x400]), 0);
                    }
                    close(&mut e, made);
                    Some(again)
                }
                _ => Some(opened(&mut e, file, 0)),
            };
            let mut map = 0;
            match way {
                "mapped" | "unmapped" => {
                    map = e.call(MMAP, [0, 4096, 1, PRIVATE, fd.unwrap()]);
                    assert!(map > 0);
                    if way == "unmapped" {
                        assert_eq!(e.call(MUNMAP, [map as u64, 4096, 0, 0, 0]), 0);
                    }
                }
                "another name" => assert_eq!(e.two(LINK, file, "/tmp/a/g"), 0),
                "renamed over" => {
                    assert_eq!(e.on(MKNOD, "/tmp/a/g", [0o100644, 0]), 0);
                    assert_eq!(e.two(RENAME, "/tmp/a/g", file), 0);
                }
                "cwd" => assert_eq!(e.on(CHDIR, "/tmp/a/d", [0, 0]), 0),
                _ => {}
            }
            let closed = matches!(way, "mapped" | "unmapped");
            if closed {
                close(&mut e, fd.unwrap());
            }
            let gone = match way {
                "folder" | "cwd" => e.on(RMDIR, "/tmp/a/d", [0, 0]),
                "fifo" => e.on(UNLINK, "/tmp/a/fifo", [0, 0]),
                "link" => e.on(UNLINK, "/tmp/a/l", [0, 0]),
                "unnamed" | "named since" | "renamed over" => 0,
                _ => e.on(UNLINK, file, [0, 0]),
            };
            assert_eq!(gone, 0, "{way}");
            let got = read_only(&mut e, "/tmp/a", whole);
            let expected = if whole && counts { EBUSY } else { 0 };
            if got != expected {
                wrong.push(format!("{way} {whole}: {got}"));
            }
            match way {
                "mapped" => assert_eq!(e.call(MUNMAP, [map as u64, 4096, 0, 0, 0]), 0),
                "cwd" => assert_eq!(e.on(CHDIR, "/", [0, 0]), 0),
                _ => {}
            }
            if let Some(fd) = fd.filter(|_| !closed) {
                close(&mut e, fd);
            }
            assert_eq!(read_only(&mut e, "/tmp/a", whole), 0, "{way} {whole}");
        }
    }
    assert!(wrong.is_empty(), "{wrong:#?}");
}

/// After `pivot_root`, what a process opened on the old root keeps that in use,
/// whenever it was opened.
#[test]
fn a_file_keeps_a_mount_from_start_up_in_use() {
    let ways = [
        ("/kept", 0),
        ("/kept", O_PATH),
        ("/kept", 1),
        ("/", 0),
        ("/to", O_PATH | O_NOFOLLOW),
        ("/fifo", O_NONBLOCK),
    ];
    let mut wrong = Vec::new();
    for (path, flags) in ways {
        // Before the tmpfs is there, once it is, and by its new name.
        for when in 0..3 {
            let mut e = Env::new();
            assert_eq!(e.on(MKNOD, "/kept", [0o100644, 0]), 0);
            assert_eq!(e.on(MKNOD, "/fifo", [0o010644, 0]), 0);
            assert_eq!(e.two(SYMLINK, "/kept", "/to"), 0);
            assert_eq!(e.on(MKDIR, "/n", [0o755, 0]), 0);
            let mut fd = None;
            if when == 0 {
                fd = Some(opened(&mut e, path, flags));
            }
            assert_eq!(e.mount("/n", 0), 0);
            if when == 1 {
                fd = Some(opened(&mut e, path, flags));
            }
            for dir in ["/n/old", "/n/proc"] {
                assert_eq!(e.on(MKDIR, dir, [0o755, 0]), 0);
            }
            assert_eq!(e.two(PIVOT_ROOT, "/n", "/n/old"), 0);
            assert_eq!(e.on(CHDIR, "/", [0, 0]), 0);
            if when == 2 {
                fd = Some(opened(&mut e, &format!("/old{path}"), flags));
            }
            // All that is on the mount, the last one first.
            let lines = e.k.files.namespaced().mounts();
            for line in lines.iter().rev() {
                let at = std::str::from_utf8(&line.path).unwrap().to_owned();
                if at.starts_with("/old/") {
                    assert_eq!(e.on(UMOUNT2, &at, [MNT_DETACH, 0]), 0, "{at}");
                }
            }
            let got = e.on(UMOUNT2, "/old", [0, 0]);
            if got != EBUSY {
                wrong.push(format!("{path} {flags:o} {when}: {got}"));
                continue;
            }
            close(&mut e, fd.unwrap());
            assert_eq!(e.on(UMOUNT2, "/old", [0, 0]), 0, "{path} {flags:o} {when}");
        }
    }
    assert!(wrong.is_empty(), "{wrong:#?}");
}

/// `openat2` with `RESOLVE_*` flags, from a descriptor of a bind mount of `/proc`.
#[test]
fn a_scoped_open_keeps_the_bind_mount_of_proc_it_is_on() {
    const NO_XDEV: u64 = 1;
    const NO_MAGICLINKS: u64 = 2;
    const BENEATH: u64 = 8;
    const IN_ROOT: u64 = 16;
    let mut wrong = Vec::new();
    for chroot in [false, true] {
        for resolve in [0, NO_XDEV, NO_MAGICLINKS, BENEATH, IN_ROOT] {
            for (source, name, kept) in [
                ("/proc", "uptime", true),
                ("/proc", "self/stat", true),
                ("/proc", "self/../uptime", true),
                ("/proc", "self", true),
                ("/proc/self", "stat", true),
                ("/proc/self", "fd/../stat", true),
                ("/proc", "../f", false),
            ] {
                if !kept && matches!(resolve, NO_XDEV | BENEATH | IN_ROOT) {
                    continue;
                }
                let label = format!("{chroot} {resolve} {source} {name}");
                let mut e = Env::new();
                for dir in ["/tmp/r", "/tmp/r/p"] {
                    assert_eq!(e.on(MKDIR, dir, [0o755, 0]), 0);
                }
                assert_eq!(e.on(MKNOD, "/tmp/r/f", [0o100644, 0]), 0);
                assert_eq!(e.on(MKNOD, "/f", [0o100644, 0]), 0);
                let mut at = "/tmp/r/p";
                assert_eq!(e.bind(source, at), 0);
                if chroot {
                    assert_eq!(e.on(CHROOT, "/tmp/r", [0, 0]), 0);
                    at = "/p";
                }
                let dir = opened(&mut e, at, 0);
                let path = e.put(0, name);
                let how = e.put(3, "");
                for (i, word) in [0u64, 0, resolve].into_iter().enumerate() {
                    let to = paludarium_types::GuestAddr(how + 8 * i as u64);
                    e.m.write(to, &word.to_le_bytes()).unwrap();
                }
                let fd = e.call(OPENAT2, [dir, path, how, 24, 0]);
                assert!(fd >= 0, "{label}: {fd}");
                close(&mut e, dir);
                let got = e.on(UMOUNT2, at, [0, 0]);
                if got != if kept { EBUSY } else { 0 } {
                    wrong.push(format!("{label}: {got}"));
                }
                close(&mut e, fd as u64);
                if got == EBUSY {
                    assert_eq!(e.on(UMOUNT2, at, [0, 0]), 0, "{label}");
                }
            }
        }
    }
    assert!(wrong.is_empty(), "{wrong:#?}");
}

/// A file of `/proc` open for writing keeps the mount it was opened through, a
/// bind mount or the one from start-up, writable, however it was opened again.
#[test]
fn a_file_of_proc_open_for_writing_keeps_its_bind_mount_writable() {
    // The flags it is opened with, and then by its descriptor's link.
    for (flags, again, busy) in [
        (0, None, false),
        (1, None, true),
        (2, None, true),
        (O_PATH, None, false),
        (1, Some(0), false),
        (0, Some(1), true),
        (O_PATH, Some(2), true),
    ] {
        for at in ["/tmp/p", "/proc"] {
            let label = format!("{at} {flags:o} {again:?}");
            let comm = format!("{at}/self/comm");
            let mut e = Env::new();
            if at != "/proc" {
                assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
                assert_eq!(e.bind("/proc", at), 0);
            }
            let mut fd = opened(&mut e, &comm, flags);
            if let Some(flags) = again {
                let link = opened(&mut e, &format!("/proc/self/fd/{fd}"), flags);
                close(&mut e, fd);
                fd = link;
            }
            let expected = if busy { EBUSY } else { 0 };
            assert_eq!(read_only(&mut e, at, false), expected, "{label}");
            close(&mut e, fd);
            assert_eq!(read_only(&mut e, at, false), 0, "{label}");
            assert_eq!(e.on(OPEN, &comm, [1, 0]), EROFS, "{label}");
        }
    }
}

/// Another thread's remount that comes once an open of a file of `/proc` found
/// the mount writable is through first, and the open is `EROFS`.
#[test]
fn an_open_of_proc_is_refused_by_a_remount_that_comes_before_it_counts() {
    for at in ["/proc", "/tmp/p"] {
        for again in [false, true] {
            let label = format!("{at} {again}");
            let mut e = Env::new();
            if at != "/proc" {
                assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
                assert_eq!(e.bind("/proc", at), 0);
            }
            let comm = format!("{at}/self/comm");
            let link = opened(&mut e, &comm, 0);
            let named = format!("/proc/self/fd/{link}");
            let ns = e.k.files.namespaced();
            let id = ns.mount_id(at.as_bytes());
            let done = Arc::new(Mutex::new(None));
            let tell = Arc::clone(&done);
            crate::page_cache::BEFORE_WRITER.with(|before| {
                *before.borrow_mut() = Some(Box::new(move || {
                    let remount = move || ns.reconfigure_mount(id, mount_flags::READONLY);
                    *tell.lock().unwrap() = Some(std::thread::spawn(remount).join().unwrap());
                }));
            });
            let got = e.on(OPEN, if again { &named } else { &comm }, [1, 0]);
            assert_eq!(*done.lock().unwrap(), Some(Ok(())), "{label}");
            assert_eq!(got, EROFS, "{label}");
        }
    }
}

/// A file of `/proc` open for writing is on the mount of the namespace it was
/// opened in: that of a copy of the namespace is another. A mount that covers
/// `/proc` since takes nothing from it.
#[test]
fn a_file_of_proc_open_for_writing_is_on_its_own_namespaces_mount() {
    const CLONE_NEWNS: u64 = 0x2_0000;
    let mut e = Env::new();
    let before = e.k.files.namespaced();
    let id = before.mount_id(b"/proc");
    let ro = |ns: &NamespacedFs, id| ns.reconfigure_mount(id, mount_flags::READONLY);
    let fd = opened(&mut e, "/proc/self/comm", 1);
    assert_eq!(e.call(UNSHARE, [CLONE_NEWNS, 0, 0, 0, 0]), 0);
    let after = e.k.files.namespaced();
    let copy = after.mount_id(b"/proc");
    assert_ne!(copy, id);
    let own = opened(&mut e, "/proc/self/comm", 1);
    let (at, kind) = (e.put(0, "/proc"), e.put(1, "proc"));
    assert_eq!(e.call(MOUNT, [kind, at, kind, 0, 0]), 0);
    assert_ne!(after.mount_id(b"/proc"), copy);
    assert_eq!(ro(&before, id), Err(Errno(16)));
    assert_eq!(ro(&after, copy), Err(Errno(16)));
    close(&mut e, own);
    assert_eq!(ro(&after, copy), Ok(()));
    assert_eq!(ro(&before, id), Err(Errno(16)));
    close(&mut e, fd);
    assert_eq!(ro(&before, id), Ok(()));
}
