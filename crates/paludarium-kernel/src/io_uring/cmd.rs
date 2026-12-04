//! `IORING_OP_URING_CMD` and `_URING_CMD128`, as Linux 7.0 runs them: a
//! command to the request's file, which only a socket takes here
//! (`io_uring_cmd_sock`).

use std::sync::Arc;

use paludarium_host::FileHandle;
use paludarium_types::Errno;

use super::{
    EOPNOTSUPP, IOSQE_BUFFER_SELECT, IOSQE_FIXED_FILE, Ring, SETUP_CQE_MIXED, SETUP_CQE32, Waits,
    Work, file_of, int_at, u32_at, u64_at,
};
use crate::syscalls::Context;

pub(super) const OP_URING_CMD: u8 = 46;

/// `IORING_URING_CMD_FIXED` and `_MULTISHOT`, the flags a command takes.
const CMD_FIXED: u32 = 1 << 0;
const CMD_MULTISHOT: u32 = 1 << 1;

/// `SOCKET_URING_OP_*`.
const SIOCINQ: u32 = 0;
const SIOCOUTQ: u32 = 1;
const GETSOCKOPT: u32 = 2;
const SETSOCKOPT: u32 = 3;
const TX_TIMESTAMP: u32 = 4;
const GETSOCKNAME: u32 = 5;

const SOL_SOCKET: u32 = 1;

/// A command, with the entry's fields it reads as it runs.
#[derive(Debug)]
pub(super) struct Cmd {
    fd: i32,
    fixed: bool,
    op: u32,
    ioprio: u16,
    /// `addr`, whose halves are also `level` and `optname`.
    addr: u64,
    len: u32,
    /// `uring_cmd_flags`, which is also `rw_flags`.
    flags: u32,
    /// `optlen`, also `splice_fd_in`.
    optlen: u32,
    /// `optval`, also `addr3`.
    optval: u64,
}

/// `io_uring_cmd_prep`: `__pad1` set, a flag it does not know, or
/// `IORING_URING_CMD_FIXED` with `_MULTISHOT`, is `EINVAL`; so is
/// `_MULTISHOT` without a selected buffer (`IOSQE_BUFFER_SELECT`), or
/// one without it.
pub(super) fn prepare(flags: u8, sqe: &[u8]) -> Result<Work, Errno> {
    let cmd_flags = u32_at(sqe, 28);
    if u32_at(sqe, 12) != 0
        || cmd_flags & !(CMD_FIXED | CMD_MULTISHOT) != 0
        || cmd_flags & (CMD_FIXED | CMD_MULTISHOT) == CMD_FIXED | CMD_MULTISHOT
        || (cmd_flags & CMD_MULTISHOT != 0) != (flags & IOSQE_BUFFER_SELECT != 0)
    {
        return Err(Errno::EINVAL);
    }
    Ok(Work::Cmd(Box::new(Cmd {
        fd: int_at(sqe, 4),
        fixed: flags & IOSQE_FIXED_FILE != 0,
        op: u32_at(sqe, 8),
        ioprio: u16::from_le_bytes([sqe[2], sqe[3]]),
        addr: u64_at(sqe, 16),
        len: u32_at(sqe, 24),
        flags: cmd_flags,
        optlen: u32_at(sqe, 44),
        optval: u64_at(sqe, 48),
    })))
}

/// Runs a command (`io_uring_cmd`): a file with no commands, which is any
/// file but a socket here, is `EOPNOTSUPP`, and so is a socket command
/// Linux 7.0 does not know.
///
/// - `SOCKET_URING_OP_SIOCINQ` and `_SIOCOUTQ` give what `ioctl`'s
///   `SIOCINQ` and `SIOCOUTQ` give on a TCP or UDP socket, whose protocol
///   answers them (`prot->ioctl`); any other socket's has no answer
///   (`EOPNOTSUPP`).
/// - `_GETSOCKOPT` takes only the socket level (`EOPNOTSUPP`), and gives
///   the length `getsockopt` leaves, which it keeps itself: `optlen` is the
///   room, not where it is.
/// - `_SETSOCKOPT` is `setsockopt` of `level`, `optname`, `optval` and
///   `optlen`.
/// - `_GETSOCKNAME` takes no `ioprio`, `len` or flags (`EINVAL`), and
///   gives the socket's name, or its peer's with `optlen` 1 (more is
///   `EINVAL`), into `addr`, with its length at `addr3`, as
///   `getsockname` and `getpeername` do.
/// - `_TX_TIMESTAMP` needs 32-byte completions (`EINVAL`), and gives no
///   timestamps here (`EOPNOTSUPP`; the limitations say so).
pub(super) fn run(c: &mut Context<'_>, ring: &Ring, cmd: &Cmd) -> (i32, u32, bool, Option<Waits>) {
    let res = match file_of(c, ring, cmd.fd, cmd.fixed) {
        Ok(found) => socket_command(c, ring, cmd, &found.file),
        Err(e) => Err(e),
    };
    let res = res.unwrap_or_else(|e| -e.0);
    (res, 0, res < 0, None)
}

fn socket_command(
    c: &mut Context<'_>,
    ring: &Ring,
    cmd: &Cmd,
    file: &Arc<dyn FileHandle>,
) -> Result<i32, Errno> {
    if !crate::sockets::is_socket(file) {
        return Err(EOPNOTSUPP);
    }
    let fits = |n: u64| i32::try_from(n).unwrap_or(i32::MAX);
    let (level, optname) = (cmd.addr as u32, (cmd.addr >> 32) as u32);
    match cmd.op {
        SIOCINQ | SIOCOUTQ => {
            let socket = crate::inet::of(file).ok_or(EOPNOTSUPP)?;
            let n = socket.queued(cmd.op == SIOCOUTQ)?;
            Ok(fits(n as u64))
        }
        GETSOCKOPT => {
            if level != SOL_SOCKET {
                return Err(EOPNOTSUPP);
            }
            let a = [0, u64::from(level), u64::from(optname), cmd.optval, 0, 0];
            let (done, len) = crate::sockets::with_option_length(cmd.optlen.cast_signed(), || {
                crate::sockets::route_file(c, 55, a, file)
            });
            done.map(|_| len)
        }
        SETSOCKOPT => {
            let a = [
                0,
                u64::from(level),
                u64::from(optname),
                cmd.optval,
                u64::from(cmd.optlen),
                0,
            ];
            crate::sockets::route_file(c, 54, a, file).map(fits)
        }
        TX_TIMESTAMP => {
            if ring.flags & (SETUP_CQE32 | SETUP_CQE_MIXED) == 0 {
                return Err(Errno::EINVAL);
            }
            Err(EOPNOTSUPP)
        }
        GETSOCKNAME => {
            if cmd.ioprio != 0 || cmd.len != 0 || cmd.flags != 0 || cmd.optlen > 1 {
                return Err(Errno::EINVAL);
            }
            let number = 51 + u64::from(cmd.optlen);
            crate::sockets::route_file(c, number, [0, cmd.addr, cmd.optval, 0, 0, 0], file)
                .map(fits)
        }
        _ => Err(EOPNOTSUPP),
    }
}
