//! Mounts of type `mqueue`: the file system of the POSIX message queues of
//! the caller's IPC namespace ([`crate::mqueue`]), one for each namespace,
//! which every mount of it shows again.
use super::{CAP_SYS_ADMIN, Refused, Value, common_flag, mnt};
use crate::syscalls::Context;
use paludarium_types::Errno;

/// The file system type.
pub(super) const KIND: &str = crate::mqueue::KIND;

/// A new mount's options. The file system has none of its own, and its
/// superblock is there already, so the common flags change nothing.
#[derive(Clone, Debug, Default)]
pub(super) struct Mqueue {
    source: Option<Vec<u8>>,
}
impl Mqueue {
    pub(super) fn fresh(source: Option<Vec<u8>>) -> Self {
        Self { source }
    }
    /// One parameter: a common superblock flag or the source, and no other.
    pub(super) fn parse(&mut self, key: &[u8], value: Value<'_>) -> Result<(), Refused> {
        if common_flag(key).is_some() {
            return Ok(());
        }
        if key != b"source" {
            let name = String::from_utf8_lossy(key);
            return Err(Refused::plain(format!(
                "mqueue: Unknown parameter '{name}'"
            )));
        }
        let Value::String(value) = value else {
            return Err(Refused::plain("Non-string source".into()));
        };
        if self.source.is_some() {
            return Err(Refused::plain("Multiple sources".into()));
        }
        self.source = Some(value.to_vec());
        Ok(())
    }
    /// Whether the caller may mount it: `CAP_SYS_ADMIN` over the user
    /// namespace that owns its IPC namespace.
    pub(super) fn capable(c: &Context<'_>) -> bool {
        let namespaces = c.group.namespaces(c.tid);
        (c.process.credentials).capable_in(CAP_SYS_ADMIN, namespaces.ipc.owner())
    }
    /// The source mountinfo shows.
    fn named(&self) -> Vec<u8> {
        self.source.clone().unwrap_or_else(|| b"none".to_vec())
    }
    /// The new mount on `target`: the privilege (`EPERM`), then, as for a
    /// tmpfs, a target that takes a mount ([`super::lock_mount`]), the
    /// caller's mounts (`EINVAL`) and a directory (`ENOTDIR`).
    pub(super) fn mount(
        &self,
        c: &Context<'_>,
        (target, refused): (&[u8], bool),
        mount_flags: u32,
    ) -> Result<u64, Errno> {
        if !Self::capable(c) {
            return Err(Errno::EPERM);
        }
        super::lock_mount(refused)?;
        if !super::check_mnt(c, &c.group.namespaces(c.tid).mnt) {
            return Err(Errno::EINVAL);
        }
        if !crate::files::mounts_directory(c, target)? {
            return Err(Errno::ENOTDIR);
        }
        let root = crate::files::mqueue_root(c, mount_flags)?;
        c.files
            .namespaced()
            .mount_generated_again(target, root, self.named(), 0, false)?;
        Ok(0)
    }
    /// The root `FSCONFIG_CMD_CREATE` finds, of the namespace the caller is
    /// in then.
    pub(super) fn found(&self, c: &Context<'_>) -> Result<Found, Errno> {
        let root = crate::files::mqueue_root(c, mnt::RELATIME)?;
        Ok(Found {
            root,
            source: self.named(),
        })
    }
}
/// The superblock a context found, which `fsmount` mounts.
#[derive(Clone)]
pub(super) struct Found {
    root: paludarium_vfs::GeneratedSource,
    source: Vec<u8>,
}
impl Found {
    /// The mount with the flags `flags` in a detached tree of its own: its
    /// path, the pin that keeps it and its ID.
    pub(super) fn fsmount(
        &self,
        c: &Context<'_>,
        flags: u32,
    ) -> Result<(Vec<u8>, paludarium_vfs::MountPin, u64), Errno> {
        let root = paludarium_vfs::GeneratedSource {
            flags,
            ..self.root.clone()
        };
        let namespaced = c.files.namespaced();
        let made =
            namespaced.mount_detached_generated_again(root, self.source.clone(), 0, false)?;
        Ok((made.0, made.1, made.2))
    }
}
