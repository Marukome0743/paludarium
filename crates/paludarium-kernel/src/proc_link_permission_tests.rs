//! What a user may do to a file that a link of `/proc` leads to
//! (`/proc/self/fd/N/name`), written out or by a symbolic link: what the
//! file's own path allows, no more and no less. The differential case
//! `by_proc_links` compares the same with Linux.
#![allow(clippy::unwrap_used, clippy::panic)]
use crate::nosymfollow_tests::Env;

const FDCWD: u64 = -100_i64 as u64;
const OPEN: u64 = 2;
const CLOSE: u64 = 3;
const CHDIR: u64 = 80;
const MKDIR: u64 = 83;
const RMDIR: u64 = 84;
const UNLINK: u64 = 87;
const SYMLINK: u64 = 88;
const CHMOD: u64 = 90;
const CHOWN: u64 = 92;
const MOUNT: u64 = 165;
const MS_BIND: u64 = 4096;
const O_PATH: u64 = 0o10_000_000;
const EACCES: i64 = -13;

/// The directories in `/tmp/w`: one a user may write, one to read and
/// search, one to search only, and one that is closed.
const DIRECTORIES: [(&str, u64); 4] = [
    ("open", 0o777),
    ("read", 0o755),
    ("search", 0o711),
    ("closed", 0o700),
];

struct Table {
    e: Env,
    /// What the names below are in: `/tmp`, or nothing under that root.
    base: &'static str,
    fd: i64,
    pid: i64,
}
impl Table {
    fn new(chroot: bool) -> Self {
        let mut e = Env::new();
        assert_eq!(e.on(MKDIR, "/tmp/w", [0o755, 0]), 0);
        for (name, mode) in DIRECTORIES {
            let at = format!("/tmp/w/{name}");
            assert_eq!(e.on(MKDIR, &at, [0o755, 0]), 0);
            assert_eq!(e.on(CHMOD, &at, [mode, 0]), 0);
        }
        assert_eq!(e.on(MKDIR, "/tmp/mine", [0o777, 0]), 0);
        assert_eq!(e.on(CHMOD, "/tmp/mine", [0o777, 0]), 0);
        // `/proc` mounted at another place.
        assert_eq!(e.on(MKDIR, "/tmp/proc", [0o755, 0]), 0);
        let (from, to) = (e.put(1, "/proc"), e.put(2, "/tmp/proc"));
        assert_eq!(e.call(MOUNT, [from, to, 0, MS_BIND, 0]), 0);
        let fd = e.on(OPEN, "/tmp/w", [0o200_000, 0]);
        assert!(fd >= 0);
        let pid = e.call(39, [0; 5]);
        assert_eq!(e.on(CHDIR, "/tmp/w", [0, 0]), 0);
        let mut base = "/tmp";
        if chroot {
            assert_eq!(e.on(161, "/tmp", [0, 0]), 0);
            base = "";
        }
        Self { e, base, fd, pid }
    }
    fn user(&mut self, user: u32) {
        let credentials = &mut self.e.t.state.credentials;
        credentials.fsuid = user;
        credentials.fsgid = user;
        credentials.uid = user;
        credentials.euid = user;
        credentials.effective = if user == 0 { u64::MAX } else { 0 };
    }
    /// The names in `directory` anew, as root: `file` for all, `secret` for
    /// root alone, `own` the user's, `sub` a directory and `link` to `file`.
    fn make(&mut self, directory: &str) {
        self.user(0);
        let base = self.base;
        let at = |name: &str| format!("{base}/w/{directory}/{name}");
        for name in ["file", "secret", "own", "link", "new", "sub"] {
            self.e.on(UNLINK, &at(name), [0, 0]);
            self.e.on(RMDIR, &at(name), [0, 0]);
        }
        for name in ["linked", "moved", "ours"] {
            self.e.on(UNLINK, &format!("{base}/mine/{name}"), [0, 0]);
        }
        for (path, owner, mode) in [
            (at("file"), 0, 0o755),
            (at("secret"), 0, 0o600),
            (at("own"), 1000, 0o700),
            (format!("{base}/mine/ours"), 1000, 0o600),
        ] {
            let fd = self.e.on(OPEN, &path, [0o101, 0o600]);
            assert!(fd >= 0, "{path}");
            self.e.call(CLOSE, [fd as u64, 0, 0, 0, 0]);
            assert_eq!(self.e.on(CHOWN, &path, [owner, owner]), 0);
            assert_eq!(self.e.on(CHMOD, &path, [mode, 0]), 0);
        }
        assert_eq!(self.e.on(MKDIR, &at("sub"), [0o755, 0]), 0);
        self.link("file", &at("link"));
    }
    fn link(&mut self, to: &str, name: &str) {
        self.e.on(UNLINK, name, [0, 0]);
        let (to, name) = (self.e.put(1, to), self.e.put(2, name));
        assert_eq!(self.e.call(SYMLINK, [to, name, 0, 0, 0]), 0);
    }
    /// What each call gives for `path`, a name in `directory`, which the call
    /// finds as it would be after [`Self::make`].
    fn calls(&mut self, user: u32, directory: &str, path: &str, by: Option<&str>) -> Vec<i64> {
        // Whether the names are still as they were made.
        let mut fresh = false;
        (0..CALLS.len())
            .map(|i| {
                let (_, number, arguments) = CALLS[i];
                if !fresh {
                    self.make(directory);
                    if let Some(target) = by {
                        self.link(target, path);
                    }
                }
                self.user(user);
                let (at, ours, to, out) = (
                    self.e.put(1, path),
                    self.e.put(2, &format!("{}/mine/ours", self.base)),
                    self.e.put(3, &format!("{}/mine/moved", self.base)),
                    self.e.put(4, "user.x"),
                );
                let a = arguments.map(|a| match a {
                    Argument::Path => at,
                    Argument::Ours => ours,
                    Argument::Moved => to,
                    Argument::Out => out,
                    Argument::Value(value) => value,
                });
                let got = self.e.call(number, a);
                // A call that failed, or that only looks, changes nothing.
                fresh = got < 0 || matches!(number, 4 | 6 | 21 | 89 | 137 | 332);
                if got > 2 && matches!(number, OPEN | 437) {
                    self.e.call(CLOSE, [got as u64, 0, 0, 0, 0]);
                }
                if number == CHDIR {
                    assert_eq!(self.e.on(CHDIR, &format!("{}/w", self.base), [0, 0]), 0);
                }
                got.min(0)
            })
            .collect()
    }
}
#[derive(Clone, Copy)]
enum Argument {
    Path,
    /// A file the user owns, in a directory of the user's.
    Ours,
    /// A name that is not there, beside it.
    Moved,
    Out,
    Value(u64),
}
use Argument::{Moved, Ours, Out, Path, Value as V};

const CALLS: [(&str, u64, [Argument; 5]); 34] = [
    ("read", OPEN, [Path, V(0), V(0), V(0), V(0)]),
    ("write", OPEN, [Path, V(1), V(0), V(0), V(0)]),
    ("both", OPEN, [Path, V(2), V(0), V(0), V(0)]),
    ("O_PATH", OPEN, [Path, V(O_PATH), V(0), V(0), V(0)]),
    ("O_TRUNC", OPEN, [Path, V(0o1000), V(0), V(0), V(0)]),
    ("O_CREAT", OPEN, [Path, V(0o101), V(0o600), V(0), V(0)]),
    ("O_DIRECTORY", OPEN, [Path, V(0o200_000), V(0), V(0), V(0)]),
    ("O_NOFOLLOW", OPEN, [Path, V(0o400_000), V(0), V(0), V(0)]),
    ("truncate", 76, [Path, V(0), V(0), V(0), V(0)]),
    ("execve", 59, [Path, V(0), V(0), V(0), V(0)]),
    ("execveat", 322, [V(FDCWD), Path, V(0), V(0), V(0)]),
    ("stat", 4, [Path, Out, V(0), V(0), V(0)]),
    ("lstat", 6, [Path, Out, V(0), V(0), V(0)]),
    ("statx", 332, [V(FDCWD), Path, V(0), V(0x7ff), Out]),
    ("access", 21, [Path, V(4), V(0), V(0), V(0)]),
    ("chmod", CHMOD, [Path, V(0o666), V(0), V(0), V(0)]),
    ("chown", CHOWN, [Path, V(1000), V(1000), V(0), V(0)]),
    ("utimensat", 280, [V(FDCWD), Path, V(0), V(0), V(0)]),
    ("readlink", 89, [Path, Out, V(64), V(0), V(0)]),
    ("getxattr", 191, [Path, Out, V(0), V(0), V(0)]),
    ("setxattr", 188, [Path, Out, Out, V(1), V(0)]),
    ("statfs", 137, [Path, Out, V(0), V(0), V(0)]),
    ("chdir", CHDIR, [Path, V(0), V(0), V(0), V(0)]),
    ("unlink", UNLINK, [Path, V(0), V(0), V(0), V(0)]),
    ("rmdir", RMDIR, [Path, V(0), V(0), V(0), V(0)]),
    ("mkdir", MKDIR, [Path, V(0o755), V(0), V(0), V(0)]),
    ("mknod", 133, [Path, V(0o010_644), V(0), V(0), V(0)]),
    ("symlink", SYMLINK, [Ours, Path, V(0), V(0), V(0)]),
    ("link to", 86, [Ours, Path, V(0), V(0), V(0)]),
    ("link of", 86, [Path, Moved, V(0), V(0), V(0)]),
    (
        "linkat of",
        265,
        [V(FDCWD), Path, V(FDCWD), Moved, V(0x400)],
    ),
    ("rename", 82, [Path, Moved, V(0), V(0), V(0)]),
    ("rename to", 82, [Ours, Path, V(0), V(0), V(0)]),
    ("rename both", 82, [Path, Path, V(0), V(0), V(0)]),
];

/// The rows that differ from the file's own path, by each way through a link of
/// `/proc`; and those of the ways that some calls do not find yet
/// (`docs/guide/limitations.md`), of which only one that gives more than the
/// path does counts.
fn differing(user: u32, chroot: bool) -> Vec<String> {
    const ENOENT: i64 = -2;
    let mut t = Table::new(chroot);
    let (fd, pid, base) = (t.fd, t.pid, t.base);
    let mut ways = vec![
        (format!("/proc/self/fd/{fd}"), !chroot),
        (format!("/proc/{pid}/fd/{fd}"), !chroot),
        ("/proc/self/cwd".to_string(), !chroot),
        (format!("/proc/self/root{base}/w"), !chroot),
        (format!("/proc/self/fd/../fd/{fd}"), false),
        (format!("/proc/..{base}/w"), false),
        (format!("/dev/./..{base}/w"), false),
        (format!("/proc/self/../..{base}/w"), false),
        (format!("/proc/./self/fd/{fd}"), false),
    ];
    if !chroot {
        ways.push((format!("/proc/thread-self/fd/{fd}"), true));
        ways.push((format!("/dev/fd/{fd}"), true));
        ways.push((format!("/tmp/proc/self/fd/{fd}"), false));
    }
    let mut wrong = Vec::new();
    for (directory, _) in DIRECTORIES {
        for name in ["file", "secret", "own", "link", "new", "sub"] {
            let below = format!("{directory}/{name}");
            let to = format!("{base}/to");
            let own = t.calls(user, directory, &format!("{base}/w/{below}"), None);
            // The same by a link that ends in it, where a call follows it.
            let own_linked = t.calls(user, directory, &to, Some(&format!("{base}/w/{below}")));
            for (i, (way, found)) in ways.iter().enumerate() {
                // Each way in one directory at least, the first in all.
                if i > 0 && directory == "search" || i % 2 == 1 && directory == "read" {
                    continue;
                }
                t.make(directory);
                t.link(way, &format!("{base}/by"));
                let target = format!("{way}/{below}");
                for (shape, path, by, expected) in [
                    ("written out", target.clone(), None, &own),
                    ("relative", format!("../..{target}"), None, &own),
                    ("by a link", format!("{base}/by/{below}"), None, &own),
                    ("a link", to.clone(), Some(&*target), &own_linked),
                ] {
                    let got = t.calls(user, directory, &path, by);
                    for (i, (call, ..)) in CALLS.iter().enumerate() {
                        let (got, expected) = (got[i], expected[i]);
                        let fine = if *found {
                            got == expected
                        } else {
                            expected != EACCES && (expected == 0 || got != 0)
                                || matches!(got, EACCES | ENOENT)
                        };
                        if !fine {
                            wrong.push(format!(
                                "{user} {call} {target} {shape}: {got}, not {expected}"
                            ));
                        }
                    }
                }
            }
        }
    }
    wrong
}
/// The table's own rows tell the permissions apart, or the comparison would
/// say nothing.
#[test]
fn the_files_own_paths_ask_for_their_permissions() {
    let mut t = Table::new(false);
    for (directory, name, user, read) in [
        ("read", "file", 1000, 0),
        ("read", "secret", 1000, EACCES),
        ("read", "secret", 0, 0),
        ("closed", "file", 1000, EACCES),
        ("closed", "own", 1000, EACCES),
        ("closed", "file", 0, 0),
    ] {
        let got = t.calls(user, directory, &format!("/tmp/w/{directory}/{name}"), None);
        assert_eq!(got[0], read, "{directory}/{name} {user}");
    }
}
#[test]
fn a_user_gets_no_more_by_a_link_of_proc_than_by_the_path() {
    let wrong = differing(1000, false);
    assert!(wrong.is_empty(), "{}\n{}", wrong.len(), wrong.join("\n"));
}
#[test]
fn a_user_under_another_root_gets_no_more_either() {
    let wrong = differing(1000, true);
    assert!(wrong.is_empty(), "{}\n{}", wrong.len(), wrong.join("\n"));
}
#[test]
fn root_and_owners_get_no_less_by_a_link_of_proc_than_by_the_path() {
    let wrong = differing(0, false);
    assert!(wrong.is_empty(), "{}\n{}", wrong.len(), wrong.join("\n"));
}
/// A walk that starts in a directory of `/proc`, and goes up out of it.
#[test]
fn a_user_whose_working_directory_is_in_proc_gets_no_more_either() {
    let mut t = Table::new(false);
    for start in ["/proc", "/proc/self", "/dev/pts", "/tmp/proc/self"] {
        for name in ["closed/file", "open/secret", "open/file"] {
            let (directory, _) = name.split_once('/').unwrap();
            t.make(directory);
            t.user(1000);
            let own = t.e.on(OPEN, &format!("/tmp/w/{name}"), [0, 0]);
            assert_eq!(t.e.on(CHDIR, start, [0, 0]), 0);
            let got = t.e.on(OPEN, &format!("../../../../tmp/w/{name}"), [0, 0]);
            assert_eq!(got.min(0), own.min(0), "{start} {name}");
            let got = t.e.on(OPEN, &format!("./../../../../tmp/w/{name}"), [0, 0]);
            assert_eq!(got.min(0), own.min(0), "{start} {name}");
            assert_eq!(t.e.on(CHDIR, "/tmp/w", [0, 0]), 0);
        }
    }
}
/// `O_CREAT` by a relative path past a link of `/proc`: the directories after
/// it are searched, and a slash after a symbolic link is refused before what
/// is there (`EISDIR`). The path from the root does the same.
#[test]
fn o_creat_past_a_link_of_proc_is_as_by_the_path() {
    const OPENAT: u64 = 257;
    const EEXIST: i64 = -17;
    const EISDIR: i64 = -21;
    let mut t = Table::new(false);
    let root = t.e.on(OPEN, "/", [0o200_000, 0]);
    assert!(root >= 0);
    t.link(".", "/tmp/w/closed/here");
    t.link("/tmp/w/read", "/tmp/w/read/there");
    t.user(1000);
    for (name, plain, exclusive) in [
        ("closed/here", EACCES, EACCES),
        ("closed/new", EACCES, EACCES),
        ("read/there", EISDIR, EEXIST),
        ("read/there/", EISDIR, EISDIR),
        ("read/new", EACCES, EACCES),
        ("open/new/", EISDIR, EISDIR),
    ] {
        for before in ["", "/"] {
            for link in [format!("fd/{root}/tmp/w"), format!("fd/{}", t.fd)] {
                let path = format!("{before}proc/self/{link}/{name}");
                for (flags, expected) in [(0o100, plain), (0o300, exclusive)] {
                    let at = t.e.put(1, &path);
                    let got = t.e.call(OPENAT, [root as u64, at, flags, 0o600, 0]);
                    assert_eq!(got, expected, "{path} {flags:o}");
                }
            }
        }
    }
}
