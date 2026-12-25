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
