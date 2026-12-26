//! Walks through links of `/proc` and symbolic links in turn: however many
//! there are, and wherever `/proc` is mounted, none leads past a check.
#![allow(clippy::unwrap_used, clippy::panic)]
use crate::nosymfollow_tests::Env;

const CHDIR: u64 = 80;
const MKDIR: u64 = 83;
const SYMLINK: u64 = 88;
const MS_BIND: u64 = 4096;
const MS_REMOUNT: u64 = 32;
const NOSYMFOLLOW: u64 = 256;

/// Every way: a mount of `/proc`, a link there, where that leads, with a `..`
/// after it or not, and by a second link where the first led; each with the
/// working directory it starts from.
fn ways(descriptors: &[(&'static str, i64)], place: &'static str) -> Vec<(&'static str, String)> {
    let mut ways = Vec::new();
    for &(to, fd) in descriptors {
        // `to` is the working directory too; `root` leads to `/` alone.
        let mut links = vec![("cwd".to_string(), to), (format!("fd/{fd}"), to)];
        if to == "/" {
            links.push(("root".to_string(), "/"));
        }
        for (link, to) in links {
            for up in ["", "/.."] {
                // On from there to `/tmp/w`.
                let on: &[&str] = match (to, up) {
                    ("/", _) => &[
                        "/tmp/w",
                        "/proc/self/cwd/../tmp/w",
                        "/tmp/proc/self/root/tmp/w",
                        "/tmp/other/self/root/../tmp/w",
                    ],
                    ("/tmp/w", "") => &["", "/../w"],
                    ("/tmp/w", _) => &["/w", "/other/self/root/tmp/w"],
                    (_, "") => &["/self/root/tmp/w", "/self/../../w"],
                    _ => &["/w"],
                };
                for rest in on {
                    ways.push((to, format!("{place}/self/{link}{up}{rest}")));
                }
            }
        }
    }
    // A program is no directory to go up from.
    ways.push(("/", format!("{place}/self/exe/..")));
    // Past another mount's by its dots.
    if place == "/tmp/proc" {
        ways.push(("/", "/tmp/proc/../other/self/root/tmp/w".into()));
    }
    ways
}
/// A way that goes up from a link of one `/proc` and into the other is refused
/// where that one is `nosymfollow`, by a call that makes or removes a name too.
#[test]
fn a_link_past_the_dots_of_another_is_asked_of_its_own_mount() {
    let mut e = Env::new();
    for at in ["/tmp/w", "/tmp/proc"] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    let (from, to) = (e.put(1, "/proc"), e.put(2, "/tmp/proc"));
    assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    let file = e.on(2, "/tmp/w/file", [0o101, 0o600]);
    e.call(3, [file as u64, 0, 0, 0, 0]);
    let fd = e.on(2, "/", [0o200_000, 0]);
    assert_eq!(e.on(CHDIR, "/", [0, 0]), 0);
    let to = e.put(2, "/proc");
    let flags = MS_BIND | MS_REMOUNT | NOSYMFOLLOW;
    assert_eq!(e.call(165, [0, to, 0, flags, 0]), 0);
    for link in ["cwd".to_string(), "root".to_string(), format!("fd/{fd}")] {
        let way = format!("/tmp/proc/self/{link}/../proc/self/cwd/../tmp/w");
        for (number, name, arguments) in [
            (2, "file", [0, 0]),
            (4, "file", [0x60_4000, 0]),
            (21, "file", [4, 0]),
            (CHDIR, "", [0, 0]),
            (2, "new", [0o101, 0o600]),
            (87, "file", [0, 0]),
            (MKDIR, "made", [0o755, 0]),
        ] {
            assert_eq!(
                e.on(number, &format!("{way}/{name}"), arguments),
                -40,
                "{number} {way}"
            );
        }
    }
}
/// No way, by however many links, shows a user what is in a closed directory.
#[test]
fn no_number_of_links_leads_past_a_closed_directory() {
    let mut e = Env::new();
    for at in ["/tmp/w", "/tmp/w/real", "/tmp/proc", "/tmp/other"] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    for at in ["/tmp/proc", "/tmp/other"] {
        let (from, to) = (e.put(1, "/proc"), e.put(2, at));
        assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    }
    // `/tmp/w/N` leads to `real` and `/tmp/w/rN` to `/`, each by N links.
    for (name, end) in [("", "real"), ("r", "/")] {
        for n in 1..=41 {
            let to = if n == 1 {
                end.into()
            } else {
                format!("{name}{}", n - 1)
            };
            let (to, at) = (e.put(1, &to), e.put(2, &format!("/tmp/w/{name}{n}")));
            assert_eq!(e.call(SYMLINK, [to, at, 0, 0, 0]), 0);
        }
    }
    e.make("/tmp/w/program");
    e.k.set_executable(b"/tmp/w/program");
    let file = e.on(2, "/tmp/w/real/file", [0o101, 0o666]);
    e.call(3, [file as u64, 0, 0, 0, 0]);
    let descriptors = ["/", "/tmp/w", "/tmp/other"].map(|at| (at, e.on(2, at, [0o200_000, 0])));
    let (mut wrong, mut open) = (Vec::new(), 0);
    for place in ["/proc", "/tmp/proc"] {
        for (cwd, way) in ways(&descriptors, place) {
            assert_eq!(e.on(CHDIR, cwd, [0, 0]), 0);
            for (before, after) in [
                (0, 1),
                (0, 34),
                (0, 38),
                (0, 39),
                (0, 40),
                (5, 33),
                (5, 36),
                (20, 21),
                (30, 15),
                (39, 1),
                (39, 39),
            ] {
                let first = if before == 0 {
                    String::new()
                } else {
                    format!("/tmp/w/r{before}")
                };
                for closed in [false, true] {
                    assert_eq!(
                        e.on(90, "/tmp/w/real", [if closed { 0o700 } else { 0o777 }, 0]),
                        0
                    );
                    let (id, caps) = if closed { (1000, 0) } else { (0, u64::MAX) };
                    for (call, number, name, arguments) in [
                        ("open", 2, "file", [0, 0]),
                        ("stat", 4, "file", [0x60_4000, 0]),
                        ("chdir", CHDIR, "", [0, 0]),
                        ("O_CREAT", 2, "new", [0o101, 0o600]),
                        ("truncate", 76, "file", [0, 0]),
                        ("chmod", 90, "file", [0o666, 0]),
                        ("mkdir", MKDIR, "made", [0o755, 0]),
                        ("unlink", 87, "new", [0, 0]),
                    ] {
                        let own = |e: &mut Env, id: u32, caps: u64| {
                            let credentials = &mut e.t.state.credentials;
                            (credentials.fsuid, credentials.fsgid) = (id, id);
                            (credentials.uid, credentials.euid) = (id, id);
                            credentials.effective = caps;
                        };
                        own(&mut e, id, caps);
                        let path = format!("{first}{}/{after}/{name}", way);
                        let got = e.on(number, &path, arguments);
                        own(&mut e, 0, u64::MAX);
                        if got > 2 {
                            e.call(3, [got as u64, 0, 0, 0, 0]);
                        }
                        e.on(84, "/tmp/w/real/made", [0, 0]);
                        assert_eq!(e.on(CHDIR, cwd, [0, 0]), 0);
                        // The same ways do lead through an open one.
                        open += usize::from(!closed && got >= 0);
                        if closed && (got >= 0 || got == -17) {
                            wrong.push(format!("{}; {path} cwd={cwd}; {call}: {got}", wrong.len()));
                        }
                    }
                }
            }
        }
    }
    assert!(
        open > 0 && wrong.is_empty(),
        "{}\n{}",
        wrong.len(),
        wrong.join("\n")
    );
}

/// Where a name of `/proc` is tells a link from a directory, wherever `/proc`
/// is mounted: `/proc/net` is one, `/proc/1/net` and `/proc/sys/net` are not.
#[test]
fn a_dot_after_a_name_of_proc_goes_up_from_what_the_name_is() {
    const OK: i64 = 0;
    const ENOENT: i64 = -2;
    const EEXIST: i64 = -17;
    const ENOTDIR: i64 = -20;
    const EISDIR: i64 = -21;
    const ENOTEMPTY: i64 = -39;
    const ELOOP: i64 = -40;
    let mut e = Env::new();
    for at in ["/tmp/w", "/tmp/proc", "/tmp/other"] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    for at in ["/tmp/proc", "/tmp/other"] {
        let (from, to) = (e.put(1, "/proc"), e.put(2, at));
        assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    }
    let to = e.put(2, "/tmp/other");
    let flags = MS_BIND | MS_REMOUNT | NOSYMFOLLOW;
    assert_eq!(e.call(165, [0, to, 0, flags, 0]), 0);
    e.make("/tmp/w/file");
    let (dir, file) = (
        e.on(2, "/tmp/w", [0o200_000, 0]),
        e.on(2, "/tmp/w/file", [0, 0]),
    );
    assert_eq!(e.on(CHDIR, "/tmp/w", [0, 0]), 0);
    let pid = e.call(39, [0; 5]);
    let mut wrong = Vec::new();
    // What `..` gives after each, and where no link is followed.
    for (name, up, unfollowed) in [
        (format!("{pid}/net"), OK, OK),
        (format!("{pid}/ns"), OK, OK),
        (format!("{pid}/fd"), OK, OK),
        (format!("{pid}/task/{pid}/net"), OK, OK),
        ("sys/net".into(), OK, OK),
        ("net".into(), OK, ELOOP),
        ("thread-self".into(), OK, ELOOP),
        ("self/net".into(), OK, ELOOP),
        (format!("{pid}/cwd"), OK, ELOOP),
        (format!("{pid}/root"), OK, ELOOP),
        (format!("{pid}/task/{pid}/cwd"), OK, ELOOP),
        (format!("{pid}/fd/{dir}"), OK, ELOOP),
        (format!("{pid}/fd/{file}"), ENOTDIR, ELOOP),
        (format!("{pid}/exe"), ENOTDIR, ELOOP),
        (format!("{pid}/ns/mnt"), ENOTDIR, ELOOP),
        (format!("{pid}/fd/99"), ENOENT, ENOENT),
        ("self/fd/99".into(), ENOENT, ELOOP),
    ] {
        for (place, up) in [("/tmp/proc", up), ("/tmp/other", unfollowed)] {
            for after in ["/..", "/./..", "/../"] {
                let path = format!("{place}/{name}{after}");
                let there = |error| if up == OK { error } else { up };
                for (call, number, arguments, expected) in [
                    ("stat", 4, [0x60_4000, 0], up),
                    ("access", 21, [0, 0], up),
                    ("chdir", CHDIR, [0, 0], up),
                    ("mkdir", MKDIR, [0o755, 0], there(EEXIST)),
                    ("unlink", 87, [0, 0], there(EISDIR)),
                    ("rmdir", 84, [0, 0], there(ENOTEMPTY)),
                ] {
                    // There is no `/proc/sys/net` here to make names in: see
                    // `a_dot_after_proc_sys_net_is_by_whose_sockets_the_guest_uses`.
                    if name == "sys/net" && matches!(call, "mkdir" | "unlink" | "rmdir") {
                        continue;
                    }
                    let got = e.on(number, &path, arguments);
                    assert_eq!(e.on(CHDIR, "/tmp/w", [0, 0]), 0);
                    if got != expected {
                        wrong.push(format!("{call} {path}: {got}, not {expected}"));
                    }
                }
            }
        }
    }
    assert!(wrong.is_empty(), "{}\n{}", wrong.len(), wrong.join("\n"));
}

/// A guest that uses the host's sockets has no `/proc/sys/net`, so `..` after it
/// is answered as after any name that is not there, where Linux, which always
/// has it, finds a directory. In a network namespace of the guest's own it is
/// there, with Linux's answers.
#[test]
fn a_dot_after_proc_sys_net_is_by_whose_sockets_the_guest_uses() {
    const NEWNET: u64 = 0x4000_0000;
    let mut e = Env::new();
    for (own, there, made, removed) in [(false, -2, -2, -2), (true, 0, -17, -21)] {
        if own {
            assert_eq!(e.call(272, [NEWNET, 0, 0, 0, 0]), 0);
        }
        for path in [
            "/proc/sys/net/..",
            "/proc/sys/net/../.",
            "/proc/sys/net/../..",
        ] {
            let got = [
                e.on(4, path, [0x60_4000, 0]),
                e.on(MKDIR, path, [0o755, 0]),
                e.on(87, path, [0, 0]),
            ];
            assert_eq!(got, [there, made, removed], "{path}, own sockets: {own}");
        }
    }
}

/// A link before others and a `..` is not missed: the mount that the second one
/// is on refuses it still, and a file has nothing above it.
#[test]
fn a_dot_after_a_name_past_a_link_of_proc_is_asked_of_each_mount() {
    let mut e = Env::new();
    for at in ["/tmp/proc", "/tmp/other", "/tmp/w", "/tmp/w/in"] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    for at in ["/tmp/proc", "/tmp/other"] {
        let (from, to) = (e.put(1, "/proc"), e.put(2, at));
        assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    }
    let to = e.put(2, "/tmp/other");
    let flags = MS_BIND | MS_REMOUNT | NOSYMFOLLOW;
    assert_eq!(e.call(165, [0, to, 0, flags, 0]), 0);
    let past = ["root", "cwd"].map(|link| format!("/tmp/proc/self/{link}"));
    for link in past {
        for (rest, expected) in [
            ("/tmp/w/in/..", 0),
            ("/tmp/w/in/../in", 0),
            ("/tmp/w/none/..", -2),
            ("/tmp/other/self/root/../tmp/w", -40),
            ("/tmp/other/self/cwd/../tmp/w", -40),
        ] {
            let path = format!("{link}{rest}");
            assert_eq!(e.on(CHDIR, "/", [0, 0]), 0);
            let got = [e.on(4, &path, [0x60_4000, 0]), e.on(21, &path, [0, 0])];
            assert_eq!(got, [expected; 2], "{path}");
        }
    }
    for path in ["/tmp/proc/self/mounts/..", "/tmp/proc/self/mounts/../comm"] {
        assert_eq!(e.on(4, path, [0x60_4000, 0]), -20, "{path}");
    }
}

/// Each way of a table: names after a link of `/proc` and dots after those, once
/// or by a second link too, and each mount refusing links in turn. One with a
/// `..` leads to the directory that these tell from where the link does.
#[test]
fn names_and_dots_after_a_link_of_proc_lead_where_they_say() {
    const NAMES: [&str; 3] = ["/a", "/b", "/c"];
    let mut e = Env::new();
    for at in [
        "/tmp/a",
        "/tmp/a/b",
        "/tmp/a/b/c",
        "/tmp/proc",
        "/tmp/other",
    ] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
    }
    for at in ["/tmp/proc", "/tmp/other"] {
        let (from, to) = (e.put(1, "/proc"), e.put(2, at));
        assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    }
    let fd = e.on(2, "/tmp", [0o200_000, 0]);
    // Each leads to `/tmp`.
    let links = ["root/tmp".into(), "cwd".into(), format!("fd/{fd}")];
    // The names, the dots and where they lead from `/tmp`.
    let on = |most: usize| {
        (0..=most).flat_map(|names| {
            (0..=names + 1).map(move |dots| {
                let to = if dots > names {
                    "/".to_string()
                } else {
                    format!("/tmp{}", NAMES[..names - dots].concat())
                };
                let text = format!("{}{}", NAMES[..names].concat(), "/..".repeat(dots));
                (text, to)
            })
        })
    };
    let mut wrong = Vec::new();
    let mut ways = 0;
    for refused in ["", "/proc", "/tmp/proc", "/tmp/other"] {
        if !refused.is_empty() {
            let to = e.put(2, refused);
            let flags = MS_BIND | MS_REMOUNT | NOSYMFOLLOW;
            assert_eq!(e.call(165, [0, to, 0, flags, 0]), 0);
        }
        for place in ["/proc", "/tmp/proc"] {
            for link in &links {
                for (first, at) in on(3) {
                    let start = format!("{place}/self/{link}{first}");
                    let mut paths = vec![(start.clone(), Ok(at.clone()))];
                    for second in &links {
                        for (more, to) in on(2) {
                            let to = match (at.as_str(), refused) {
                                ("/tmp", "/tmp/other") => Err(-40),
                                ("/tmp", _) => Ok(to),
                                _ => Err(-2),
                            };
                            paths.push((format!("{start}/other/self/{second}{more}"), to));
                        }
                    }
                    // From `/`, the kernel's own `/proc`, by a mounted one before it.
                    for second in links.iter().filter(|_| at == "/" && place != "/proc") {
                        for (more, to) in on(2) {
                            let to = if refused == "/proc" { Err(-40) } else { Ok(to) };
                            paths.push((format!("{start}/proc/self/{second}{more}"), to));
                        }
                    }
                    for (path, to) in paths {
                        if !path.contains("/..") {
                            continue;
                        }
                        // Without a `..` after the last link of a `/proc` mounted
                        // at another place, only these two calls find a name
                        // past it yet.
                        let last = path.rsplit("/self/").next().unwrap();
                        let own = path.contains("/../proc/self/");
                        let calls = if own || last.contains("/..") { 5 } else { 2 };
                        let to = if refused == place { Err(-40) } else { to };
                        ways += 1;
                        assert_eq!(e.on(CHDIR, "/tmp", [0, 0]), 0);
                        let expected = to.as_ref().map_or_else(|error| *error, |_| 0);
                        let made = if expected == 0 { -17 } else { expected };
                        let opened = e.on(2, &path, [0o200_000, 0]);
                        if opened >= 0 {
                            e.call(3, [opened as u64, 0, 0, 0, 0]);
                        }
                        let got = [
                            e.on(4, &path, [0x60_4000, 0]),
                            e.on(21, &path, [0, 0]),
                            opened.min(0),
                            e.on(MKDIR, &path, [0o755, 0]),
                            e.on(CHDIR, &path, [0, 0]),
                        ];
                        let all = [expected, expected, expected, made, expected];
                        let mut right = got[..calls] == all[..calls];
                        if let (true, 5, Ok(to)) = (right, calls, &to) {
                            let at = e.call(79, [0x60_4000, 256, 0, 0, 0]);
                            let mut cwd = vec![0; usize::try_from(at).unwrap()];
                            e.m.read(paludarium_types::GuestAddr(0x60_4000), &mut cwd)
                                .unwrap();
                            right = cwd == [to.as_bytes(), &[0]].concat();
                        }
                        if !right {
                            wrong.push(format!("refused={refused} {path}: {got:?}, not {to:?}"));
                        }
                    }
                }
            }
        }
        let to = e.put(2, refused);
        if !refused.is_empty() {
            assert_eq!(e.call(165, [0, to, 0, MS_BIND | MS_REMOUNT, 0]), 0);
        }
    }
    assert!(
        wrong.is_empty(),
        "{} of {ways}\n{}",
        wrong.len(),
        wrong.join("\n")
    );
}

/// A way up from a link of a `/proc` mounted at another place, for a user: the
/// first thing on it that refuses the walk is told, a directory the user may not
/// search or a link its mount refuses, and before either that no descriptor is
/// free. A name is made where a second link leads.
#[test]
fn what_comes_first_on_a_way_up_from_a_link_of_proc_is_told() {
    let mut e = Env::new();
    for (at, mode) in [
        ("/tmp/proc", 0o755),
        ("/tmp/deep", 0o777),
        ("/tmp/shut", 0o700),
    ] {
        assert_eq!(e.on(MKDIR, at, [0o755, 0]), 0);
        assert_eq!(e.on(90, at, [mode, 0]), 0);
    }
    let (from, to) = (e.put(1, "/proc"), e.put(2, "/tmp/proc"));
    assert_eq!(e.call(165, [from, to, 0, MS_BIND, 0]), 0);
    assert_eq!(e.on(CHDIR, "/tmp", [0, 0]), 0);
    let made = "/tmp/proc/self/cwd/deep/../../proc/self/cwd/deep/new";
    assert_eq!(e.on(MKDIR, made, [0o755, 0]), 0);
    assert_eq!(e.on(4, "/tmp/deep/new", [0x60_4000, 0]), 0);
    let removed = "proc/self/cwd/deep/../../proc/self/cwd/deep/new";
    assert_eq!(e.on(84, removed, [0, 0]), 0);
    assert_eq!(e.on(4, "/tmp/deep/new", [0x60_4000, 0]), -2);
    // The limits, of no descriptor and as they were.
    let limits = [0, 1024, 1024, 1024].map(u64::to_le_bytes).concat();
    e.m.write(paludarium_types::GuestAddr(0x60_5000), &limits)
        .unwrap();
    for refused in [false, true] {
        if refused {
            let to = e.put(2, "/tmp/proc");
            let flags = MS_BIND | MS_REMOUNT | NOSYMFOLLOW;
            assert_eq!(e.call(165, [0, to, 0, flags, 0]), 0);
            assert_eq!(e.call(117, [1000, 1000, 1000, 0, 0]), 0);
        } else {
            assert_eq!(e.call(117, [1000, 1000, 0, 0, 0]), 0);
        }
        let past = if refused { -40 } else { -13 };
        for (path, error) in [
            ("proc/self/cwd/deep/../shut/x", past),
            ("shut/../proc/self/cwd/deep/../shut/x", -13),
            ("proc/self/exe/../x", if refused { -40 } else { -20 }),
            ("proc/self/none/../x", if refused { -40 } else { -2 }),
        ] {
            for path in [path.to_string(), format!("/tmp/{path}")] {
                let got = [
                    e.on(4, &path, [0x60_4000, 0]),
                    e.on(21, &path, [0, 0]),
                    e.on(CHDIR, &path, [0, 0]),
                    e.on(MKDIR, &path, [0o755, 0]),
                    e.on(87, &path, [0, 0]),
                    e.on(2, &path, [0, 0]),
                ];
                assert_eq!(got, [error; 6], "refused {refused}: {path}");
                assert_eq!(e.call(160, [7, 0x60_5000, 0, 0, 0]), 0);
                assert_eq!(e.on(2, &path, [0, 0]), -24, "refused {refused}: {path}");
                assert_eq!(e.call(160, [7, 0x60_5010, 0, 0, 0]), 0);
            }
        }
        if !refused {
            assert_eq!(e.call(117, [0, 0, 0, 0, 0]), 0);
        }
    }
}
