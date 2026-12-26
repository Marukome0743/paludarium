//! Which attributes a descriptor's file takes, by the kind of file it is and
//! by who asks: every pair of `attribute_kinds.txt`, whose answers are Linux
//! 7.4's.
#![allow(clippy::unwrap_used)]
use crate::nosymfollow_tests::Env;
use paludarium_types::GuestAddr;

/// A line for each caller and kind of file. A name of [`NAMES`] has the
/// answers of `fgetxattr`, `fremovexattr` and `fsetxattr`; the last column
/// those of `fchmod` to the mode it has, of `fchown` to no one, to the owner
/// it has and to another, and of `futimens` to now and to a time.
const ANSWERS: &str = include_str!("attribute_kinds.txt");
const NAMES: [&str; 10] = [
    "user.t",
    "trusted.t",
    "security.t",
    "system.t",
    "other.t",
    "plain",
    "user.",
    "trusted.",
    "security.",
    "system.",
];
const OUT: u64 = 0x60_4000;
const NOBODY: u32 = 65534;

/// A descriptor of `kind`, made by the caller.
fn descriptor(e: &mut Env, kind: &str) -> u64 {
    let word = |e: &Env, at: u64, value: u32| {
        e.m.write(GuestAddr(OUT + at), &value.to_le_bytes())
            .unwrap();
    };
    let fd = match kind {
        "file" => e.on(2, "/tmp/m/f", [2, 0]),
        "proc" => e.on(2, "/proc", [0, 0]),
        "proc file" => e.on(2, "/proc/uptime", [0, 0]),
        "sysctl" => e.on(2, "/proc/sys/kernel/ostype", [0, 0]),
        "task fd" => e.on(2, "/proc/self/fd", [0, 0]),
        "namespace" => e.on(2, "/proc/self/ns/uts", [0, 0]),
        "pts" => e.on(2, "/dev/pts", [0, 0]),
        "queue" => {
            for (at, value) in [(0, 0), (8, 1), (16, 8), (24, 0)] {
                word(e, at, value);
                word(e, at + 4, 0);
            }
            let name = e.put(0, "attributes");
            let fd = e.call(240, [name, 0o102, 0o644, OUT, 0]);
            assert_eq!(e.on(241, "attributes", [0, 0]), 0);
            fd
        }
        "pipe" | "socket" => {
            let made = if kind == "pipe" {
                e.call(293, [OUT, 0, 0, 0, 0])
            } else {
                e.call(53, [1, 1, 0, OUT, 0])
            };
            assert_eq!(made, 0, "{kind}");
            let mut fd = [0; 4];
            e.m.read(GuestAddr(OUT), &mut fd).unwrap();
            i64::from(u32::from_le_bytes(fd))
        }
        "memfd" => e.on(319, "attributes", [0, 0]),
        "huge memfd" => e.on(319, "attributes", [4, 0]),
        "eventfd" => e.call(290, [0; 5]),
        "epoll" => e.call(291, [0; 5]),
        "timerfd" => e.call(283, [1, 0, 0, 0, 0]),
        "inotify" => e.call(294, [0; 5]),
        "pidfd" => e.call(434, [1, 0, 0, 0, 0]),
        "signalfd" => {
            word(e, 0, 1 << 9);
            word(e, 4, 0);
            e.call(289, [u64::MAX, OUT, 8, 0, 0])
        }
        "io_uring" => {
            e.m.write(GuestAddr(OUT), &[0; 120]).unwrap();
            e.call(425, [1, OUT, 0, 0, 0])
        }
        "fanotify" => e.call(300, [0; 5]),
        "userfaultfd" => e.call(323, [1, 0, 0, 0, 0]),
        "secret" => e.call(447, [0; 5]),
        "fscontext" => e.on(430, "tmpfs", [0, 0]),
        _ => panic!("no {kind}"),
    };
    assert!(fd >= 0, "{kind}: {fd}");
    fd as u64
}

/// The answers, in the form of [`ANSWERS`].
fn answers(e: &mut Env, fd: u64) -> String {
    let mut line = String::new();
    for name in NAMES {
        let (name, value) = (e.put(6, name), e.put(7, "abc"));
        let got = e.call(193, [fd, name, OUT, 64, 0]);
        let dropped = e.call(199, [fd, name, 0, 0, 0]);
        let set = e.call(190, [fd, name, value, 3, 0]);
        if set == 0 {
            assert_eq!(e.call(199, [fd, name, 0, 0, 0]), 0);
        }
        line += &format!("{got}/{dropped}/{set} ");
    }
    assert_eq!(e.call(5, [fd, OUT, 0, 0, 0]), 0);
    let mut status = [0; 12];
    e.m.read(GuestAddr(OUT + 24), &mut status).unwrap();
    let word = |at: usize| u32::from_le_bytes(status[at..at + 4].try_into().unwrap());
    let (mode, uid, gid) = (word(0) & 0o7777, word(4), word(8));
    let none = u64::from(u32::MAX);
    let mut change = |n, a: [u64; 4]| e.call(n, [a[0], a[1], a[2], a[3], 0]);
    let mode = change(91, [fd, mode.into(), 0, 0]);
    let nothing = change(93, [fd, none, none, 0]);
    let same = change(93, [fd, uid.into(), gid.into(), 0]);
    let other = change(93, [fd, 1, 2, 0]);
    if other == 0 {
        assert_eq!(change(93, [fd, uid.into(), gid.into(), 0]), 0);
    }
    let now = change(280, [fd, 0, 0, 0]);
    let given: Vec<u8> = [5u64, 6, 7, 8]
        .iter()
        .flat_map(|v| v.to_le_bytes())
        .collect();
    e.m.write(GuestAddr(OUT), &given).unwrap();
    let given = e.call(280, [fd, 0, OUT, 0, 0]);
    line + &format!("{mode}/{nothing}/{same}/{other}/{now}/{given}")
}

#[test]
fn every_kind_of_file_answers_as_linux_does() {
    let mut wrong = Vec::new();
    for line in ANSWERS.lines().filter(|line| !line.starts_with('#')) {
        let (who, rest) = line.split_once(": ").unwrap();
        let (kind, expected) = rest.split_once(": ").unwrap();
        let mut e = Env::new();
        if who == "nobody" {
            assert_eq!(e.on(90, "/tmp/m/f", [0o666, 0]), 0);
            // By the calls, after which its own `/proc` files are root's.
            let nobody = u64::from(NOBODY);
            for call in [119, 117] {
                assert_eq!(e.call(call, [nobody, nobody, nobody, 0, 0]), 0);
            }
        }
        let fd = descriptor(&mut e, kind);
        let got = answers(&mut e, fd);
        if got != expected {
            wrong.push(format!("{who}: {kind}:\n  Linux {expected}\n  here  {got}"));
        }
    }
    assert!(wrong.is_empty(), "{}", wrong.join("\n"));
}

/// A queue's file has no attributes by its path either.
#[test]
fn a_queue_has_no_attributes_by_its_path() {
    let mut e = Env::new();
    let fd = descriptor(&mut e, "queue");
    for (at, value) in [(0, 0), (8, 1), (16, 8), (24, 0)] {
        e.m.write(GuestAddr(OUT + at), &u64::to_le_bytes(value))
            .unwrap();
    }
    let name = e.put(0, "named");
    assert!(e.call(240, [name, 0o102, 0o644, OUT, 0]) > 0);
    for name in ["user.t", "trusted.t"] {
        let (name, value) = (e.put(6, name), e.put(7, "abc"));
        assert_eq!(e.call(193, [fd, name, OUT, 64, 0]), -95);
        for path in ["/dev/mqueue/named", "/dev/mqueue"] {
            let path = e.put(5, path);
            assert_eq!(e.call(191, [path, name, OUT, 64, 0]), -95);
            assert_eq!(e.call(197, [path, name, 0, 0, 0]), -95);
            assert_eq!(e.call(188, [path, name, value, 3, 0]), -95);
        }
    }
}

/// `futimens` tells of a descriptor it cannot use before a time that is none.
#[test]
fn a_descriptor_that_is_not_open_comes_before_a_time_that_is_none() {
    let mut e = Env::new();
    let fd = e.on(2, "/tmp/m/f", [0, 0]) as u64;
    let named = e.on(2, "/tmp/m/f", [0o10_000_000, 0]) as u64;
    let bad: Vec<u8> = [0u64, 1_000_000_000, 0, 0]
        .iter()
        .flat_map(|v| v.to_le_bytes())
        .collect();
    e.m.write(GuestAddr(OUT), &bad).unwrap();
    for (fd, answer) in [(fd, -22), (named, -9), (99, -9)] {
        assert_eq!(e.call(280, [fd, 0, OUT, 0, 0]), answer);
    }
    // By a path too: after its flags and a file that is not there.
    let link = format!("/proc/self/fd/{fd}");
    for (path, flags, answer) in [
        ("/tmp/m/f", 0, -22),
        ("/tmp/m/absent", 0, -2),
        ("/tmp/m/absent", 0x100, -2),
        ("/tmp/m/absent", 1, -22),
        ("/tmp/m/f/x", 0, -20),
        ("/proc/uptime", 0, -22),
        ("/proc/absent", 0, -2),
        ("/dev/null", 0, -22),
        (&link, 0, -22),
        (&link, 0x100, -22),
        ("/proc/self/fd/99", 0, -2),
    ] {
        let at = e.put(1, path);
        e.m.write(GuestAddr(OUT), &bad).unwrap();
        let got = e.call(280, [-100i64 as u64, at, OUT, flags, 0]);
        assert_eq!(got, answer, "{path} {flags:#x}");
    }
}

/// `/dev`, `/dev/pts` and a terminal take a mode, an owner and a time by a
/// descriptor as by their path, and each way shows it.
#[test]
fn directories_of_devices_and_terminals_change_by_a_descriptor() {
    let mut e = Env::new();
    let master = e.on(2, "/dev/ptmx", [2, 0]) as u64;
    e.m.write(GuestAddr(OUT), &0u32.to_le_bytes()).unwrap();
    assert_eq!(e.call(16, [master, 0x4004_5431, OUT, 0, 0]), 0);
    for (path, flags, inode) in [
        ("/dev", 0, None),
        ("/dev/pts", 0, Some(1)),
        ("/dev/pts/0", 2, Some(3)),
    ] {
        let fd = e.on(2, path, [flags, 0]) as u64;
        // Inode, mode, owner, group and modification time.
        let status = |e: &mut Env, named: bool| {
            let answer = if named {
                e.on(4, path, [OUT, 0])
            } else {
                e.call(5, [fd, OUT, 0, 0, 0])
            };
            assert_eq!(answer, 0, "{path}");
            let mut b = [0; 104];
            e.m.read(GuestAddr(OUT), &mut b).unwrap();
            let long = |at: usize| u64::from_le_bytes(b[at..at + 8].try_into().unwrap());
            let word = |at: usize| u32::from_le_bytes(b[at..at + 4].try_into().unwrap());
            (
                long(8),
                word(24) & 0o7777,
                word(28),
                word(32),
                long(88),
                long(96),
            )
        };
        let first = status(&mut e, true).0;
        assert!(inode.is_none_or(|inode| inode == first), "{path}: {first}");
        for (by_name, seconds) in [(false, 7u64), (true, 9)] {
            let given: Vec<u8> = [5, 6, seconds, 8u64]
                .iter()
                .flat_map(|v| v.to_le_bytes())
                .collect();
            let mode = 0o700 + seconds;
            let changed = if by_name {
                let name = e.put(0, path);
                e.m.write(GuestAddr(OUT), &given).unwrap();
                [
                    e.call(90, [name, mode, 0, 0, 0]),
                    e.call(92, [name, seconds, 2, 0, 0]),
                    e.call(280, [-100i64 as u64, name, OUT, 0, 0]),
                ]
            } else {
                e.m.write(GuestAddr(OUT), &given).unwrap();
                [
                    e.call(91, [fd, mode, 0, 0, 0]),
                    e.call(93, [fd, seconds, 2, 0, 0]),
                    e.call(280, [fd, 0, OUT, 0, 0]),
                ]
            };
            assert_eq!(changed, [0; 3], "{path}");
            for named in [false, true] {
                assert_eq!(
                    status(&mut e, named),
                    (first, mode as u32, seconds as u32, 2, seconds, 8),
                    "{path}, by its name: {by_name}, shown by it: {named}"
                );
            }
        }
    }
}

/// The attributes of the kernel's own files stay with the file, whichever
/// way it is reached, and those of a process with the process: a pidfd of
/// another has none of them, and one of a process already reaped still has
/// them.
#[test]
fn the_kernels_own_files_keep_attributes() {
    let mut e = Env::new();
    let value = |e: &mut Env, by: [u64; 2], name: &str| {
        let name = e.put(6, name);
        e.call(by[0], [by[1], name, OUT, 64, 0])
    };
    for (path, spaces) in [
        ("/dev/null", &["trusted.t", "security.t"][..]),
        ("/dev/full", &["trusted.t"]),
        ("/dev/ptmx", &["trusted.t"]),
        ("/dev", &["user.t", "trusted.t", "security.t"]),
        ("/sys", &["trusted.t", "security.t"]),
        ("/sys/devices/system/cpu/online", &["trusted.t"]),
    ] {
        let fd = e.on(2, path, [0, 0]) as u64;
        for name in spaces {
            let (n, v) = (e.put(6, name), e.put(7, "abc"));
            assert_eq!(value(&mut e, [193, fd], name), -61, "{path} {name}");
            assert_eq!(e.call(190, [fd, n, v, 3, 0]), 0, "{path} {name}");
            let by_path = e.put(0, path);
            assert_eq!(value(&mut e, [191, by_path], name), 3, "{path} {name}");
            assert_eq!(value(&mut e, [193, fd], name), 3, "{path} {name}");
            assert_eq!(e.call(197, [by_path, n, 0, 0, 0]), 0, "{path} {name}");
            assert_eq!(value(&mut e, [193, fd], name), -61, "{path} {name}");
        }
    }
    // A FIFO's open end has those of its node.
    assert_eq!(e.on(133, "/tmp/m/fifo", [0o010_600, 0]), 0);
    let fd = e.on(2, "/tmp/m/fifo", [2, 0]) as u64;
    let (n, v) = (e.put(6, "trusted.t"), e.put(7, "abc"));
    assert_eq!(e.call(190, [fd, n, v, 3, 0]), 0);
    let by_path = e.put(0, "/tmp/m/fifo");
    assert_eq!(value(&mut e, [191, by_path], "trusted.t"), 3);
}
