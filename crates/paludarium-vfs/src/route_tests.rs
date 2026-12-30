use super::*;
use crate::{
    CommonFlags, HostFs, MemFs, MountTable, MountedFs, NamespacedFs, NewTmpfs, Settings,
    mount_flags,
};
use paludarium_types::Errno;

fn tmpfs() -> NewTmpfs {
    NewTmpfs {
        fs: MemFs::new(),
        settings: Settings {
            blocks: 0,
            inodes: 0,
            super_options: String::new(),
            parsed: Arc::new(()),
            show: None,
        },
        read_only: false,
        common: CommonFlags::default(),
        flags: mount_flags::RELATIME,
        source: b"none".to_vec(),
        owner: None,
        kind: "tmpfs",
    }
}

fn put(fs: &dyn FileSystem, path: &str, text: &str) {
    let file = fs.open(path.as_bytes(), 66, 0o644).unwrap();
    file.write(text.as_bytes()).unwrap();
}
/// `/a/dir` with files and directories, and its mount before `cover` covers
/// it: a bind mount of `/other`, or a mount in memory.
fn covered(bind: bool) -> (Arc<NamespacedFs>, Route) {
    let base = MemFs::new();
    for dir in ["/a", "/a/dir", "/a/dir/sub", "/other", "/other/sub"] {
        base.mkdir(dir.as_bytes(), 0o755).unwrap();
    }
    for (path, text) in [
        ("/a/beside", "beside"),
        ("/a/dir/both", "below"),
        ("/a/dir/own", "own"),
        ("/a/dir/sub/deep", "deep below"),
        ("/other/both", "on top"),
        ("/other/cover", "cover"),
        ("/other/sub/deep", "deep on top"),
    ] {
        put(&base, path, text);
    }
    base.symlink(b"/a/dir/both", b"/a/dir/absolute").unwrap();
    base.symlink(b"own", b"/a/dir/relative").unwrap();
    let lower: Arc<dyn FileSystem> = Arc::new(MountedFs::new(base));
    let table = MountTable::new(&*lower);
    let fs = Arc::new(NamespacedFs::new(lower, table));
    let on = fs.held_there(b"/a/dir").unwrap();
    if bind {
        fs.bind(b"/other", b"/a/dir", false).unwrap();
    } else {
        fs.mount(b"/a/dir", tmpfs()).unwrap();
        fs.mkdir(b"/a/dir/sub", 0o755).unwrap();
        for (path, text) in [
            ("/a/dir/both", "on top"),
            ("/a/dir/cover", "cover"),
            ("/a/dir/sub/deep", "deep on top"),
        ] {
            put(&*fs, path, text);
        }
    }
    (fs, Route::on(on, b"/a/dir".to_vec()))
}
fn text(walks: &Walks, place: &Route) -> Option<String> {
    let found = walks.at(place).read_file(place.shown()).ok()?;
    Some(String::from_utf8(found.to_vec()).unwrap())
}

#[test]
fn a_place_below_a_cover_is_walked_from_there_and_another_from_the_root() {
    for bind in [true, false] {
        let (fs, dir) = covered(bind);
        let walks = Walks::new(fs);
        for (name, below, top) in [
            ("both", Some("below"), Some("on top")),
            ("own", Some("own"), None),
            ("cover", None, Some("cover")),
            ("sub/deep", Some("deep below"), Some("deep on top")),
            ("./both", Some("below"), Some("on top")),
            ("relative", Some("own"), None),
            // A step back is on the cover, as an absolute link leads.
            ("sub/../both", Some("on top"), Some("on top")),
            ("../dir/both", Some("on top"), Some("on top")),
            ("../beside", Some("beside"), Some("beside")),
            ("absolute", Some("on top"), None),
        ] {
            let name = name.as_bytes();
            assert_eq!(text(&walks, &dir.join(name)).as_deref(), below, "{dir:?}");
            let root = Route::from_root(b"/a/dir".to_vec()).join(name);
            assert_eq!(text(&walks, &root).as_deref(), top, "{root:?}");
        }
    }
}

/// Whether a file may be written and which mount counts it is asked of the one
/// it is opened on.
#[test]
fn every_call_below_a_cover_is_of_the_covered_mount() {
    const FILE: &[u8] = b"/a/dir/both";
    for bind in [true, false] {
        let (fs, dir) = covered(bind);
        let under = fs.held_mount(b"/a", true).unwrap().unique();
        let below = Walks::new(Arc::clone(&fs) as _).at(&dir);
        let of = |fs: &dyn FileSystem| {
            let (file, on) = fs.open_held(FILE, 0, 0).unwrap();
            let at = |held: Option<HeldMount>| held.unwrap().unique();
            (
                [
                    on.map_or_else(|| fs.mount_unique(FILE).unwrap(), |on| on.mount.unique()),
                    at(fs.held_mount(FILE, true)),
                    at(fs.held_mount(FILE, false)),
                    at(fs.held_there(FILE)),
                    fs.mount_unique(FILE).unwrap(),
                    fs.mount_writer(FILE, true).unwrap().unwrap().unique(),
                ],
                file.stat().unwrap().inode,
                fs.metadata(FILE, true).unwrap().inode,
                fs.mount_pin(FILE).map(|pin| pin.unique()),
                fs.kept_file(FILE, true).is_some(),
                fs.read_only(FILE, true).mount,
                fs.walk_end(FILE, true),
            )
        };
        let told = Some((FILE.to_vec(), true));
        let (mounts, opened, found, pin, kept, read_only, end) = of(&*below);
        assert_eq!(mounts, [under; 6]);
        assert_eq!((opened, pin, kept, read_only), (found, None, false, false));
        assert_eq!(end, told);
        let (mounts, opened, found, pin, kept, read_only, end) = of(&*fs);
        assert_eq!(mounts, [mounts[0]; 6]);
        assert_ne!(mounts[0], under);
        assert_eq!((opened, pin), (found, Some(mounts[0])));
        assert_eq!((kept, read_only, end), (!bind, false, told));
        // Those that leave the directory tell no path that would lead below.
        assert_eq!(below.walk_end(b"/a/dir/sub/../both", true), None);
        assert_eq!(below.walk_end(b"/a/dir/absolute", true), None);
    }
}

#[test]
fn calls_that_change_names_do_so_below_the_cover() {
    for bind in [true, false] {
        let (fs, dir) = covered(bind);
        let below = Walks::new(Arc::clone(&fs) as _).at(&dir);
        let there = |fs: &dyn FileSystem, name: &[u8]| {
            fs.metadata(&[b"/a/dir/", name].concat(), false).is_ok()
        };
        below.mkdir(b"/a/dir/made", 0o755).unwrap();
        put(&*below, "/a/dir/new", "new");
        below.link(b"/a/dir/new", b"/a/dir/linked").unwrap();
        below.rename(b"/a/dir/new", b"/a/dir/cover").unwrap();
        below.unlink(b"/a/dir/both", false).unwrap();
        for (name, under, top) in [
            (&b"made"[..], true, false),
            (b"linked", true, false),
            (b"new", false, false),
            (b"cover", true, true),
            (b"both", false, true),
        ] {
            let found = (there(&*below, name), there(&*fs, name));
            assert_eq!(found, (under, top), "{}", name.escape_ascii());
        }
        assert_eq!(&*fs.read_file(b"/a/dir/cover").unwrap(), b"cover");
    }
}

#[test]
fn a_step_up_leaves_the_covered_directory_and_what_holds_a_file_does_not() {
    let (fs, dir) = covered(true);
    let walks = Walks::new(Arc::clone(&fs) as _);
    let deep = dir.join(b"sub/deep");
    let sub = walks.holder(&deep);
    assert_eq!(sub, dir.join(b"sub"));
    // The covered directory itself, whose file is there still.
    let holder = walks.holder(&sub);
    assert_eq!(holder, dir);
    assert_eq!(
        text(&walks, &holder.join(b"both")).as_deref(),
        Some("below")
    );
    let up = walks.up(&sub);
    assert_eq!(up, Route::from_root(b"/a/dir".to_vec()));
    assert_ne!(up, dir);
    assert_eq!(text(&walks, &up.join(b"both")).as_deref(), Some("on top"));
    let above = walks.holder(&dir);
    assert_eq!(above.shown(), b"/a");
    assert_eq!(
        text(&walks, &above.join(b"beside")).as_deref(),
        Some("beside")
    );
    let root = walks.holder(&above);
    assert_eq!(
        (root.shown(), walks.holder(&root).shown()),
        (&b"/"[..], &b"/"[..])
    );
    // Out of a mount by its root, to the directory that one is in.
    let on = fs.held_mount(b"/a/dir", true).unwrap();
    let cover = Route::on(on, b"/a/dir".to_vec());
    assert_eq!(
        text(&walks, &cover.join(b"both")).as_deref(),
        Some("on top")
    );
    assert_eq!(walks.holder(&cover), above);
}

#[test]
fn a_place_on_a_mount_that_is_not_here_is_walked_from_the_root() {
    let (fs, dir) = covered(true);
    let on = fs.held_mount(b"/a/dir", true).unwrap();
    let gone = Route::on(on, b"/a/dir".to_vec());
    fs.umount(fs.mount_id(b"/a/dir"), false).unwrap();
    let walks = Walks::new(fs);
    assert_eq!(text(&walks, &gone.join(b"both")).as_deref(), Some("below"));
    assert_eq!(text(&walks, &dir.join(b"both")).as_deref(), Some("below"));
}

#[test]
fn a_mount_made_read_only_is_so_for_what_is_opened_on_it() {
    const FILE: &[u8] = b"/a/dir/both";
    const RDWR: u32 = 2;
    let rofs = Some(Errno(30));
    for bind in [true, false] {
        for under in [true, false] {
            let (fs, dir) = covered(bind);
            let of: &[u8] = if under { b"/a" } else { b"/a/dir" };
            let on = fs.held_mount(of, true).unwrap();
            fs.reconfigure_mount(on.id(), mount_flags::READONLY)
                .unwrap();
            let below = Walks::new(Arc::clone(&fs) as _).at(&dir);
            for (fs, read_only) in [(&*below, under), (&*fs as &dyn FileSystem, !under)] {
                let expected = if read_only { rofs } else { None };
                assert_eq!(fs.read_only(FILE, true).mount, read_only);
                assert_eq!(fs.mount_writer(FILE, true).err(), expected);
                let held = fs.held_mount(FILE, true).unwrap();
                assert_eq!(held.writer().err(), expected);
                let (_, on) = fs.open_held(FILE, RDWR, 0).unwrap();
                assert_eq!(on.unwrap().mount.writer().err(), expected);
                // One that makes a file.
                let made = fs.open_held(b"/a/dir/made", 0o102, 0o600);
                assert_eq!(made.err(), expected, "{bind} {under}");
            }
        }
    }
}

#[test]
fn an_open_that_may_make_its_file_finds_or_makes_it_below_the_cover() {
    const CREAT_RDWR: u32 = 0o102;
    for bind in [true, false] {
        let (fs, dir) = covered(bind);
        let walks = Walks::new(Arc::clone(&fs) as _);
        for (name, before) in [
            (&b"own"[..], Some("own")),
            (b"both", Some("below")),
            (b"cover", None),
        ] {
            let place = dir.join(name);
            assert_eq!(text(&walks, &place).as_deref(), before);
            let (file, on) = walks
                .at(&place)
                .open_held(&place, CREAT_RDWR, 0o600)
                .unwrap();
            let on = on.map(|on| on.mount.unique());
            assert_eq!(on, fs.held_mount(b"/a", true).map(|on| on.unique()));
            file.seek(0, 2).unwrap();
            file.write(b"+").unwrap();
            let after = [before.unwrap_or_default(), "+"].concat();
            assert_eq!(text(&walks, &place), Some(after));
        }
        assert_eq!(&*fs.read_file(b"/a/dir/cover").unwrap(), b"cover");
        assert_eq!(&*fs.read_file(b"/a/dir/both").unwrap(), b"on top");
        assert_eq!(fs.metadata(b"/a/dir/own", false).err(), Some(Errno(2)));
    }
}

#[test]
fn a_call_with_two_places_takes_them_from_one_start() {
    const EXDEV: Errno = Errno(18);
    let (fs, dir) = covered(true);
    let walks = Walks::new(Arc::clone(&fs) as _);
    let root = Route::from_root("/a/dir");
    let (below, top) = (dir.join(b"own"), root.join(b"cover"));
    let (new_below, new_top) = (dir.join(b"new"), root.join(b"new"));
    for (old, new, answer) in [
        (&below, &new_top, Err(EXDEV)),
        (&top, &new_below, Err(EXDEV)),
        (&below, &new_below, Ok(())),
        (&top, &new_top, Ok(())),
    ] {
        assert_eq!(walks.link(old, new), answer, "{old:?} {new:?}");
        // To a third name, as one file's two names stay as they are.
        let from = if answer.is_ok() { new } else { old };
        let to = new.clone().followed_by(b"er");
        assert_eq!(walks.rename_with(from, &to, 0), answer, "{from:?} {to:?}");
        let moved = answer.is_ok().then(|| text(&walks, old)).flatten();
        assert_eq!(text(&walks, &to), moved, "{to:?}");
        assert_eq!(text(&walks, new), None, "{new:?}");
    }
    assert_eq!(text(&walks, &below).as_deref(), Some("own"));
    assert_eq!(text(&walks, &top).as_deref(), Some("cover"));
}

/// `/a/dir` and `/a/dir/sub` of [`covered`], once `/a` is covered too.
#[test]
fn a_cover_farther_up_covers_what_is_below_it() {
    let (fs, dir) = covered(true);
    let under = fs.held_mount(b"/a", true).unwrap();
    let cover = fs.held_mount(b"/a/dir", true).unwrap();
    let walks = Walks::new(Arc::clone(&fs) as _);
    let on = |mount: &HeldMount, place: &str| {
        walks.on(Some(MountNumber::Unique(mount.unique())), place.as_bytes())
    };
    let root = |place: &str| Route::from_root(place);
    // Only the directory below the cover needs a start.
    assert_eq!(on(&under, "/a"), root("/a"));
    assert_eq!(on(&under, "/a/dir"), dir);
    assert_eq!(on(&cover, "/a/dir"), root("/a/dir"));
    fs.mount(b"/a", tmpfs()).unwrap();
    fs.mkdir(b"/a/dir", 0o755).unwrap();
    put(&*fs, "/a/dir/both", "topmost");
    for (mount, both) in [(&under, "below"), (&cover, "on top")] {
        let dir = on(mount, "/a/dir");
        assert_eq!(text(&walks, &dir.join(b"both")).as_deref(), Some(both));
        // Up from the directory the walk is on top of all that is on `/a`.
        assert_eq!(walks.up(&dir), root("/a"));
        assert_eq!(walks.up(&dir.join(b"sub")), on(&cover, "/a/dir"));
        // What holds it stays below.
        assert_eq!(walks.holder(&dir), Route::on(under.clone(), b"/a".to_vec()));
        assert_eq!(walks.normalized(&dir.join(b"../dir")), Ok(root("/a/dir")));
        // The end of a walk there leads there again.
        let end = |rest: &[u8]| walks.walk_end(&dir.join(rest), true).unwrap().0;
        assert_eq!(text(&walks, &end(b"both")).as_deref(), Some(both));
        assert_eq!(
            text(&walks, &end(b"sub/../both")).as_deref(),
            Some("on top")
        );
        assert_eq!(
            text(&walks, &end(b"../dir/both")).as_deref(),
            Some("topmost")
        );
    }
    assert_eq!(
        text(&walks, &root("/a/dir/both")).as_deref(),
        Some("topmost")
    );
    assert_eq!(on(&under, "/a").shown(), b"/a");
    assert_ne!(on(&under, "/a"), root("/a"));
    assert_eq!(on(&under, "/other"), root("/other"));
}

/// The two names of a call, each from a start of its own, on one mount.
#[test]
fn a_call_with_two_starts_on_one_mount_does_what_one_start_does() {
    for same in [true, false] {
        let (fs, dir) = covered(true);
        let walks = Walks::new(Arc::clone(&fs) as _);
        let on = fs.held_mount(b"/a", true).unwrap();
        let sub = Route::on(on, b"/a/dir/sub".to_vec());
        let (old, new) = if same {
            (dir.join(b"own"), dir.join(b"sub/new"))
        } else {
            (dir.join(b"own"), sub.join(b"new"))
        };
        let there = |place: &Route| text(&walks, place);
        assert_eq!(walks.link(&old, &new), Ok(()));
        assert_eq!(there(&new).as_deref(), Some("own"));
        let back = dir.join(b"back");
        assert_eq!(walks.rename_with(&new, &back, 0), Ok(()));
        assert_eq!((there(&new), there(&back).as_deref()), (None, Some("own")));
        assert_eq!(walks.rename_with(&sub.join(b"deep"), &back, 2), Ok(()));
        assert_eq!(there(&back).as_deref(), Some("deep below"));
        // One on the covered mount by a path, which leads there from outside.
        let outside = Route::from_root("/a/beside");
        assert_eq!(walks.rename_with(&back, &outside, 0), Ok(()));
        assert_eq!(there(&outside).as_deref(), Some("deep below"));
        // A directory does not go into itself, whichever way it is named.
        let into = walks.rename_with(&dir.join(b"sub"), &sub.join(b"itself"), 0);
        assert_eq!(into, Err(Errno::EINVAL));
    }
}

#[test]
fn a_route_keeps_its_start_while_its_path_goes_through_it() {
    let (fs, dir) = covered(true);
    let walks = Walks::new(fs as _);
    let deep = dir.join(b"sub/deep");
    // The start is told apart, but not from the text.
    let from_root = |path: &str| Route::from_root(path);
    assert_ne!(deep, from_root("/a/dir/sub/deep"));
    assert!(deep == b"/a/dir/sub/deep" && deep == *b"/a/dir/sub/deep".to_vec());
    assert_eq!(deep.parted(), (dir.clone(), &b"/sub/deep"[..]));
    assert_eq!(
        from_root("/a/dir").parted(),
        (from_root("/"), &b"/a/dir"[..])
    );
    assert_eq!(deep.prefix(b"/a/dir/sub".len()), dir.join(b"sub"));
    assert_eq!(deep.prefix(b"/a/dir".len()), dir);
    assert_eq!(deep.prefix(b"/a".len()), from_root("/a"));
    for (path, above) in [("/a", "/"), ("/", "/"), ("", "/")] {
        assert_eq!(walks.holder(&from_root(path)), from_root(above), "{path}");
    }
    let on = dir.start().unwrap().0.clone();
    assert_eq!(Route::on(on, b"/a/dir//".to_vec()), dir);
    let mut slashed = dir.clone();
    slashed.end_in_slash();
    slashed.end_in_slash();
    assert_eq!(slashed, dir.clone().followed_by(b"/"));
    assert_eq!(walks.normalized(&slashed), Ok(dir.clone()));
    for (rest, whole) in [
        (&b"./sub//deep/"[..], dir.join(b"sub/deep")),
        (b"sub/../own", from_root("/a/dir/own")),
        (b"sub/deep/../own", dir.join(b"sub/own")),
        (b"../dir/own", from_root("/a/dir/own")),
        (b"../../../b", from_root("/b")),
    ] {
        assert_eq!(walks.normalized(&dir.join(rest)), Ok(whole), "{rest:?}");
    }
    assert_eq!(
        walks.normalized(&from_root("/a/./b/../c")),
        Ok(from_root("/a/c"))
    );
}
