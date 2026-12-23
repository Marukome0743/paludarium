//! What sockets hold against the memory limit (`limits.memory`), through
//! the system call interface.
use super::*;
use crate::socket_memory;
use paludarium_mmu::MemoryMeter;
use std::collections::BTreeMap;

const SENDTO: u64 = 44;
const RECVFROM: u64 = 45;
const CLOSE: u64 = 3;
const MSG_PEEK: u64 = 2;
const NONBLOCK: u64 = 0x800;
/// More than any of these sockets holds here.
const PLENTY: u64 = 1 << 30;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Kind {
    Unix(u64),
    Udp,
    Tcp,
}
const KINDS: [Kind; 5] = [
    Kind::Unix(1),
    Kind::Unix(2),
    Kind::Unix(5),
    Kind::Udp,
    Kind::Tcp,
];

fn limited(allow: &[&str], max: u64) -> (Fixture, Arc<MemoryMeter>) {
    let f = network_fixture(allow);
    let meter = Arc::new(MemoryMeter::new(max));
    f.kernel.count_sockets(Arc::clone(&meter));
    (f, meter)
}
/// A sender and its receiver, connected, neither blocking.
fn connected(f: &mut Fixture, kind: Kind) -> (u64, u64) {
    match kind {
        Kind::Unix(kind) => pair(f, 53, [1, kind | NONBLOCK, 0, DATA, 0, 0]),
        Kind::Udp => {
            let to = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
            inet_address(f, DATA + 0x100, [127, 0, 0, 1], 0);
            assert_eq!(f.ret(49, [to, DATA + 0x100, 16, 0, 0, 0]), 0);
            let name = name_of(f, 51, to);
            let from = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
            let port = u16::from_be_bytes([name[2], name[3]]);
            inet_address(f, DATA + 0x100, [127, 0, 0, 1], port);
            assert_eq!(f.ret(42, [from, DATA + 0x100, 16, 0, 0, 0]), 0);
            (from, to)
        }
        Kind::Tcp => {
            let (listener, port) = loopback_listener(f, 5);
            let from = loopback_client(f, port);
            let to = f.ret(288, [listener, 0, 0, NONBLOCK, 0, 0]);
            assert_eq!(f.ret(CLOSE, [listener, 0, 0, 0, 0, 0]), 0);
            assert_eq!(f.ret(72, [from, 4, NONBLOCK, 0, 0, 0]), 0);
            (from, to)
        }
    }
}
fn send(f: &mut Fixture, fd: u64, len: u64) -> u64 {
    f.ret(SENDTO, [fd, DATA + 0x1000, len, 0, 0, 0])
}
fn receive_bytes(f: &mut Fixture, fd: u64, len: u64, flags: u64) -> u64 {
    f.ret(RECVFROM, [fd, DATA + 0x2000, len, flags, 0, 0])
}
/// Whether a send of `len` bytes ends the process.
fn send_ends(f: &mut Fixture, fd: u64, len: u64) -> bool {
    match f.next(SENDTO, [fd, DATA + 0x1000, len, 0, 0, 0]) {
        Next::Resume => false,
        next => {
            assert_eq!(next, Next::Exit(ExitStatus::Signaled(9)));
            true
        }
    }
}

#[test]
fn a_send_that_does_not_fit_the_memory_limit_ends_its_process() {
    for kind in KINDS {
        let (mut f, meter) = limited(&[], PLENTY);
        let (from, _to) = connected(&mut f, kind);
        assert_eq!(meter.used(), 0, "{kind:?}");
        assert_eq!(send(&mut f, from, 1000), 1000);
        let one = meter.used();
        assert!(one >= 1000, "{kind:?}: {one}");

        // What it takes and no more fits.
        let (mut f, meter) = limited(&[], one);
        let (from, _to) = connected(&mut f, kind);
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert_eq!(meter.used(), one, "{kind:?}");
        assert!(send_ends(&mut f, from, 4000), "{kind:?}");
        assert_eq!(meter.used(), one, "{kind:?}");
        // It is told once.
        assert!(!socket_memory::take_over());

        let (mut f, meter) = limited(&[], one - 1);
        let (from, _to) = connected(&mut f, kind);
        assert!(send_ends(&mut f, from, 1000), "{kind:?}");
        assert_eq!(meter.used(), 0, "{kind:?}");
    }
}

#[test]
fn what_leaves_a_socket_counts_no_more() {
    for kind in KINDS {
        let (mut f, meter) = limited(&[], PLENTY);
        let (from, to) = connected(&mut f, kind);
        for _ in 0..3 {
            assert_eq!(send(&mut f, from, 1000), 1000);
        }
        let held = meter.used();
        assert!(held >= 3000, "{kind:?}: {held}");
        // Neither a peek nor another descriptor counts it again, nor does
        // closing that one give it back.
        assert_eq!(receive_bytes(&mut f, to, 1000, MSG_PEEK), 1000);
        assert_eq!(meter.used(), held, "{kind:?}");
        let copy = f.ret(32, [to, 0, 0, 0, 0, 0]);
        assert_eq!(meter.used(), held, "{kind:?}");
        assert_eq!(f.ret(CLOSE, [copy, 0, 0, 0, 0, 0]), 0);
        assert_eq!(meter.used(), held, "{kind:?}");
        // Nor does a fork, or that child's end.
        assert!((f.ret(57, [0; 6]) as i64) > 0);
        assert_eq!(meter.used(), held, "{kind:?}");
        drop(f.kernel.take_child());
        assert_eq!(meter.used(), held, "{kind:?}");
        for _ in 0..3 {
            assert_eq!(receive_bytes(&mut f, to, 1000, 0), 1000);
        }
        assert_eq!(meter.used(), 0, "{kind:?}");

        // Closed unread, it goes with the sockets.
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert!(meter.used() > 0);
        assert_eq!(f.ret(CLOSE, [to, 0, 0, 0, 0, 0]), 0);
        assert_eq!(f.ret(CLOSE, [from, 0, 0, 0, 0, 0]), 0);
        assert_eq!(meter.used(), 0, "{kind:?}");
    }
}

#[test]
fn a_netlink_socket_at_the_memory_limit_is_as_one_with_a_full_buffer() {
    let (mut f, meter) = limited(&[], 0);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    // RTM_GETLINK, a dump.
    let len = netlink_request(&f, DATA + 0x1000, 18, 0x301, 1, &[0; 16]);
    assert_eq!(send(&mut f, fd, len), len);
    assert_eq!(meter.used(), 0);
    assert_eq!(
        receive_bytes(&mut f, fd, 0x1000, 0),
        Errno(105).to_syscall_return()
    );
}

#[test]
fn a_netlink_message_counts_with_its_buffer() {
    let (mut f, meter) = limited(&[], PLENTY);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    let len = netlink_request(&f, DATA + 0x1000, 18, 0x301, 1, &[0; 16]);
    assert_eq!(send(&mut f, fd, len), len);
    let held = meter.used();
    let first = receive_bytes(&mut f, fd, 0x1000, 0);
    assert_eq!(held, crate::skb::truesize(first as usize) as u64);
}

/// Leaves no room for a netlink message; the socket to read for some.
fn filled(f: &mut Fixture, meter: &MemoryMeter) -> u64 {
    let (from, to) = connected(f, Kind::Unix(1));
    while meter.max() - meter.used() >= 768 {
        let room = meter.max() - meter.used();
        let one = if room > 5000 { 4000 } else { 1 };
        assert_eq!(send(f, from, one), one);
    }
    to
}

#[test]
fn a_dump_the_memory_limit_has_no_room_for_ends_and_can_be_asked_again() {
    // RTM_GETLINK's, and nlctrl's of its own policies (CTRL_CMD_GETPOLICY,
    // CTRL_ATTR_FAMILY_ID).
    let links = (0, 18, vec![0; 16]);
    let policies = (16, 16, vec![10, 2, 0, 0, 6, 0, 1, 0, 16, 0, 0, 0]);
    for (protocol, kind, payload) in [links, policies] {
        let open = |f: &mut Fixture| f.ret(41, [16, 3 | NONBLOCK, protocol, 0, 0, 0]);
        let ask = |f: &mut Fixture, fd| {
            let len = netlink_request(f, DATA + 0x1000, kind, 0x301, 1, &payload);
            assert_eq!(send(f, fd, len), len);
        };
        let (mut f, _) = limited(&[], PLENTY);
        let fd = open(&mut f);
        ask(&mut f, fd);
        let whole = netlink_replies(&mut f, fd);
        // NLMSG_DONE, after more than that.
        assert!(whole.len() > 1);
        assert_eq!(whole.last().unwrap().0, 3);

        let (mut f, meter) = limited(&[], 60_000);
        let to = filled(&mut f, &meter);
        let fd = open(&mut f);
        ask(&mut f, fd);
        assert_eq!(
            receive_bytes(&mut f, fd, 0x1000, 0),
            Errno(105).to_syscall_return()
        );
        // It is told once, and there is nothing more to come.
        for _ in 0..2 {
            assert_eq!(
                receive_bytes(&mut f, fd, 0x1000, 0),
                Errno::EAGAIN.to_syscall_return()
            );
        }
        let mut asked = (fd as u32).to_le_bytes().to_vec();
        asked.extend([1, 0, 0, 0]);
        f.mem.write(GuestAddr(DATA + 0x80), &asked).unwrap();
        assert_eq!(f.ret(7, [DATA + 0x80, 1, 0, 0, 0, 0]), 0);
        while receive_bytes(&mut f, to, 0x1000, 0) as i64 > 0 {}
        ask(&mut f, fd);
        assert_eq!(netlink_replies(&mut f, fd), whole);
        assert_eq!(meter.used(), 0);
    }
}

#[test]
fn a_netlink_socket_told_of_a_loss_by_so_error_hears_the_next_message() {
    let (mut f, meter) = limited(&[], 60_000);
    let to = filled(&mut f, &meter);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    // NLMSG_NOOP with NLM_F_ACK: answered with an NLMSG_ERROR of 0.
    let ask = |f: &mut Fixture| {
        let len = netlink_request(f, DATA + 0x1000, 1, 5, 1, &[]);
        assert_eq!(send(f, fd, len), len);
    };
    ask(&mut f);
    f.mem
        .write(GuestAddr(DATA + 0x84), &4u32.to_le_bytes())
        .unwrap();
    // SO_ERROR takes it.
    assert_eq!(f.ret(55, [fd, 1, 4, DATA + 0x80, DATA + 0x84, 0]), 0);
    let mut error = [0; 4];
    f.mem.read(GuestAddr(DATA + 0x80), &mut error).unwrap();
    assert_eq!(u32::from_le_bytes(error), 105);
    while receive_bytes(&mut f, to, 0x1000, 0) as i64 > 0 {}
    ask(&mut f);
    assert_eq!(netlink_replies(&mut f, fd).len(), 1);
}

#[test]
fn a_dump_peeked_at_the_memory_limit_goes_on_as_it_is_read() {
    let (mut f, meter) = limited(&[], 60_000);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    let len = netlink_request(&f, DATA + 0x1000, 18, 0x301, 1, &[0; 16]);
    assert_eq!(send(&mut f, fd, len), len);
    // Its first part is queued, and there is no room for the next.
    filled(&mut f, &meter);
    let first = receive_bytes(&mut f, fd, 0x1000, MSG_PEEK);
    assert!((first as i64) > 0);
    assert_eq!(receive_bytes(&mut f, fd, 0x1000, MSG_PEEK), first);
    assert_eq!(receive_bytes(&mut f, fd, 0x1000, 0), first);
    let rest = netlink_replies(&mut f, fd);
    assert_eq!(rest.last().unwrap().0, 3);
}

#[test]
fn a_dump_whose_end_waits_for_memory_is_still_going_on() {
    let (mut f, meter) = limited(&[], 60_000);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    let ask = |f: &mut Fixture, seq| {
        let len = netlink_request(f, DATA + 0x1000, 18, 0x301, seq, &[0; 16]);
        assert_eq!(send(f, fd, len), len);
    };
    ask(&mut f, 1);
    // The links are queued, and there is no room for the NLMSG_DONE.
    let to = filled(&mut f, &meter);
    assert!(receive_bytes(&mut f, fd, 0x1000, MSG_PEEK) as i64 > 0);
    while receive_bytes(&mut f, to, 0x1000, 0) as i64 > 0 {}
    // Another is refused (EBUSY), and the first ends.
    ask(&mut f, 2);
    let replies = netlink_replies(&mut f, fd);
    let errors: Vec<_> = replies.iter().filter(|reply| reply.0 == 2).collect();
    assert_eq!(errors.len(), 1);
    assert_eq!(
        (errors[0].2, &errors[0].4[..4]),
        (2, &(-16i32).to_le_bytes()[..])
    );
    let last = replies.last().unwrap();
    assert_eq!((last.0, last.2), (3, 1));
}

/// Gives lo 200 IPv4 addresses, whose dump takes several parts, by the
/// netlink socket `fd`.
fn addressed(f: &mut Fixture, fd: u64) {
    for last in 1..=200 {
        // RTM_NEWADDR of 10.9.0.x/32.
        let mut address = vec![2, 32, 0, 0, 1, 0, 0, 0];
        address.extend([8, 0, 2, 0, 10, 9, 0, last]);
        let len = netlink_request(f, DATA + 0x1000, 20, 0x405, 1, &address);
        assert_eq!(send(f, fd, len), len);
        assert_eq!(netlink_replies(f, fd)[0].4[..4], [0; 4]);
    }
}
/// Where the longest read of a dump, 32 KiB, has room.
fn long_buffer(f: &mut Fixture) -> u64 {
    // mmap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS.
    let at = f.ret(9, [0, 0x8000, 3, 0x22, u64::MAX, 0]);
    assert_eq!(at % 0x1000, 0);
    at
}
/// What `fd`'s datagrams, read into the `most` bytes at `at`, hold until it
/// has none, by each request's sequence number: the bytes of its messages, whether its
/// `NLMSG_DONE` came, and an `NLMSG_ERROR`'s number, if any; and whether one
/// was `ENOBUFS`.
fn dumps(
    f: &mut Fixture,
    fd: u64,
    (at, most): (u64, u64),
) -> (BTreeMap<u32, (usize, bool, i32)>, bool) {
    let (mut out, mut lost) = (BTreeMap::new(), false);
    loop {
        let n = f.ret(RECVFROM, [fd, at, most, 0, 0, 0]);
        if n == Errno(105).to_syscall_return() {
            lost = true;
            continue;
        }
        if n == Errno::EAGAIN.to_syscall_return() {
            return (out, lost);
        }
        assert!(n <= most, "{}", n as i64);
        let mut raw = vec![0; n as usize];
        f.mem.read(GuestAddr(at), &mut raw).unwrap();
        let word = |at: usize| u32::from_le_bytes(raw[at..at + 4].try_into().unwrap());
        let mut next = 0;
        while next < raw.len() {
            let len = word(next) as usize;
            let of: &mut (usize, bool, i32) = out.entry(word(next + 8)).or_default();
            match word(next + 4) as u16 {
                2 => of.2 = word(next + 16).cast_signed(),
                3 => {
                    assert!(!of.1, "ended twice");
                    of.1 = true;
                }
                _ => {
                    assert!(!of.1, "more after its end");
                    of.0 += len;
                }
            }
            next += len.next_multiple_of(4);
        }
    }
}

#[test]
fn a_dump_is_whole_or_tells_of_its_loss_however_much_memory_is_left() {
    let (mut f, meter) = limited(&[], 60_000);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    addressed(&mut f, fd);
    let buffer = long_buffer(&mut f);
    let mut seq = 1;
    // RTM_GETADDR of IPv4's.
    let mut ask = |f: &mut Fixture| {
        seq += 1;
        let len = netlink_request(f, DATA + 0x1000, 22, 0x301, seq, &[2, 0, 0, 0, 0, 0, 0, 0]);
        assert_eq!(send(f, fd, len), len);
        seq
    };
    let one = ask(&mut f);
    let whole = dumps(&mut f, fd, (buffer, 0x1000)).0[&one].0;
    assert!(whole > 12_000);
    let (from, to) = connected(&mut f, Kind::Unix(1));
    let (mut ended, mut told, mut refused) = (0, 0, 0);
    for most in [0x1000, 0x2000, 0x8000] {
        for left in (0..=24_000).step_by(800) {
            for (peek, second) in [(false, false), (true, false), (false, true), (true, true)] {
                let case = format!("most={most} left={left} peek={peek} second={second}");
                while meter.max() - meter.used() >= left + 768 {
                    let room = meter.max() - meter.used() - left;
                    let bytes = if room > 5000 { 4000 } else { 1 };
                    assert_eq!(send(&mut f, from, bytes), bytes, "{case}");
                }
                let first = ask(&mut f);
                // A look takes the error too.
                let peeked = peek.then(|| f.ret(RECVFROM, [fd, buffer, most, MSG_PEEK, 0, 0]));
                let peeked = peeked == Some(Errno(105).to_syscall_return());
                let other = second.then(|| ask(&mut f));
                let (got, lost) = dumps(&mut f, fd, (buffer, most));
                for asked in core::iter::once(first).chain(other) {
                    match got.get(&asked) {
                        Some(&(bytes, true, _)) => {
                            assert_eq!(bytes, whole, "{case}");
                            ended += 1;
                        }
                        Some(&(0, false, error)) if error != 0 => {
                            assert_eq!(error, -16, "{case}");
                            refused += 1;
                        }
                        // Lost, in part or before it began.
                        _ => {
                            assert!(lost || peeked, "{case}");
                            told += 1;
                        }
                    }
                }
                // Nothing of it is left to stop the next.
                while receive_bytes(&mut f, to, 0x1000, 0) as i64 > 0 {}
                let after = ask(&mut f);
                let (got, lost) = dumps(&mut f, fd, (buffer, most));
                assert_eq!((got[&after], lost), ((whole, true, 0), false), "{case}");
                assert_eq!(meter.used(), 0, "{case}");
            }
        }
    }
    assert!(
        ended > 0 && told > 0 && refused > 0,
        "{ended} {told} {refused}"
    );
}

#[test]
fn a_dump_takes_a_page_at_a_time_where_the_memory_limit_has_no_room_for_more() {
    let start = |max| {
        let (mut f, meter) = limited(&[], max);
        let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
        addressed(&mut f, fd);
        // RTM_GETADDR of IPv4's.
        let len = netlink_request(&f, DATA + 0x1000, 22, 0x301, 1, &[2, 0, 0, 0, 0, 0, 0, 0]);
        assert_eq!(send(&mut f, fd, len), len);
        (f, meter, fd)
    };
    let long = (DATA + 0x2000, 0x2000);
    let (mut f, _, fd) = start(PLENTY);
    let whole = dumps(&mut f, fd, long).0[&1];
    assert!(whole.0 > 12_000);

    let (mut f, meter, fd) = start(60_000);
    filled(&mut f, &meter);
    // A longer read asks for longer parts, of which there is no memory for
    // one once the first is read.
    let first = receive_bytes(&mut f, fd, long.1, 0);
    assert!((first as i64) > 0);
    let (rest, lost) = dumps(&mut f, fd, long);
    let (bytes, ended, error) = rest[&1];
    assert_eq!((first as usize + bytes, ended, error), whole);
    assert!(!lost);
}

#[test]
fn a_dump_the_receive_buffer_has_no_room_for_goes_on_after_a_later_receive() {
    let (mut f, meter) = limited(&[], 60_000);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    let file = f.kernel.files.descriptor(fd).unwrap().file;
    let ask = |f: &mut Fixture, seq| {
        let len = netlink_request(f, DATA + 0x1000, 18, 0x301, seq, &[0; 16]);
        assert_eq!(send(f, fd, len), len);
    };
    // As `mq_notify`'s cookies fill it, with no memory either.
    let to = filled(&mut f, &meter);
    let socket = crate::netlink::of(&file).unwrap();
    assert!(socket.charge(1 << 24));
    ask(&mut f, 1);
    for error in [Errno(105), Errno::EAGAIN] {
        assert_eq!(
            receive_bytes(&mut f, fd, 0x1000, 0),
            error.to_syscall_return()
        );
    }
    socket.uncharge(1 << 24);
    while receive_bytes(&mut f, to, 0x1000, 0) as i64 > 0 {}
    // The dump is still going on (EBUSY), and reading that sends it on.
    ask(&mut f, 2);
    let replies = netlink_replies(&mut f, fd);
    let kinds: Vec<u16> = replies.iter().map(|reply| reply.0).collect();
    assert_eq!(replies[0].4[..4], (-16i32).to_le_bytes());
    assert_eq!((kinds[0], kinds[1]), (2, 16));
    assert_eq!(kinds.last(), Some(&3));
}

#[test]
fn a_netlink_socket_full_of_charges_alone_is_congested() {
    let mut f = network_fixture(&[]);
    let fd = f.ret(41, [16, 3 | NONBLOCK, 0, 0, 0, 0]);
    let file = f.kernel.files.descriptor(fd).unwrap().file;
    let socket = crate::netlink::of(&file).unwrap();
    let ask = |f: &mut Fixture| {
        let len = netlink_request(f, DATA + 0x1000, 1, 5, 1, &[]);
        assert_eq!(send(f, fd, len), len);
    };
    // As `mq_notify`'s cookies fill it.
    assert!(socket.charge(1 << 24));
    ask(&mut f);
    assert_eq!(int_option(&mut f, fd, 1, 4), (0, 105));
    socket.uncharge(1 << 24);
    // Until a receive finds the queue empty, it hears nothing.
    ask(&mut f);
    assert_eq!(
        receive_bytes(&mut f, fd, 0x1000, 0),
        Errno::EAGAIN.to_syscall_return()
    );
    ask(&mut f);
    assert_eq!(netlink_replies(&mut f, fd).len(), 1);
}

#[test]
fn a_segment_the_memory_limit_refuses_leaves_the_ones_before_it_heard_of() {
    let ask = |f: &mut Fixture| {
        let udp = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
        inet_address(f, DATA + 0x100, [10, 0, 0, 1], 53);
        assert_eq!(f.ret(42, [udp, DATA + 0x100, 16, 0, 0, 0]), 0);
        // Answered at once: NXDOMAIN.
        let len = dns_query(f, DATA + 0x1000, "other.org", 1);
        assert_eq!(dns_query(f, DATA + 0x1000 + len, "other.org", 1), len);
        // UDP_SEGMENT.
        f.mem
            .write(GuestAddr(DATA + 0x80), &(len as u32).to_le_bytes())
            .unwrap();
        assert_eq!(f.ret(54, [udp, 17, 103, DATA + 0x80, 4, 0]), 0);
        (udp, len)
    };
    let (mut f, meter) = limited(&["example.com"], PLENTY);
    let (udp, len) = ask(&mut f);
    assert_eq!(send(&mut f, udp, 2 * len), 2 * len);
    let two = meter.used();

    let (mut f, _) = limited(&["example.com"], two - 1);
    let (udp, len) = ask(&mut f);
    let token = f.kernel.files.readiness.token.value();
    assert!(send_ends(&mut f, udp, 2 * len));
    assert_ne!(f.kernel.files.readiness.token.value(), token);
    let first = f.kernel.files.descriptor(udp).unwrap().file;
    assert_eq!(first.readiness().unwrap().0 & 1, 1);
}

#[test]
fn a_transmit_stamp_the_memory_limit_drops_signals_nobody() {
    for (max, signalled) in [(PLENTY, true), (5000, false)] {
        let (mut f, _) = limited(&[], max);
        let (from, _to) = connected(&mut f, Kind::Tcp);
        f.mem
            .write(GuestAddr(DATA + 0x80), &0x12u32.to_le_bytes())
            .unwrap();
        assert_eq!(f.ret(54, [from, 1, 37, DATA + 0x80, 4, 0]), 0);
        // SIGIO, blocked, is seen pending.
        const SIGIO: u64 = 1 << 28;
        f.mem.write_u64(GuestAddr(DATA + 0x88), SIGIO).unwrap();
        assert_eq!(f.ret(14, [0, DATA + 0x88, 0, 8, 0, 0]), 0);
        let me = f.ret(39, [0; 6]);
        assert_eq!(f.ret(72, [from, 8, me, 0, 0, 0]), 0);
        assert_eq!(f.ret(72, [from, 4, 0x2000 | NONBLOCK, 0, 0, 0]), 0);
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert_eq!(f.ret(127, [DATA + 0x90, 8, 0, 0, 0, 0]), 0);
        let pending = f.mem.read_u64(GuestAddr(DATA + 0x90)).unwrap();
        assert_eq!(pending & SIGIO != 0, signalled, "{max}");
    }
}

#[test]
fn a_query_to_the_dns_stub_counts_until_it_is_answered() {
    let ask = |f: &mut Fixture| {
        let udp = f.ret(41, [2, 2 | NONBLOCK, 0, 0, 0, 0]);
        inet_address(f, DATA + 0x100, [10, 0, 0, 1], 53);
        assert_eq!(f.ret(42, [udp, DATA + 0x100, 16, 0, 0, 0]), 0);
        (udp, dns_query(f, DATA + 0x1000, "example.com", 1))
    };
    let (mut f, meter) = limited(&["example.com:443"], PLENTY);
    let (udp, len) = ask(&mut f);
    assert_eq!(send(&mut f, udp, len), len);
    let one = meter.used();
    assert!(one > len, "{one}");
    for sent in 2..4 {
        assert_eq!(send(&mut f, udp, len), len);
        assert_eq!(meter.used(), sent * one);
    }
    for (_, lookup) in f.host.lookups.lock().unwrap().iter() {
        lookup.finish(Ok(vec!["192.0.2.5".parse().unwrap()]));
    }
    for _ in 0..3 {
        assert!(receive_bytes(&mut f, udp, 512, 0) as i64 > 0);
    }
    assert_eq!(meter.used(), 0);

    let (mut f, _) = limited(&["example.com:443"], one - 1);
    let (udp, len) = ask(&mut f);
    assert!(send_ends(&mut f, udp, len));
}

#[test]
fn a_tcp_transmit_stamp_counts_until_it_is_read() {
    let (mut f, meter) = limited(&[], PLENTY);
    let (from, to) = connected(&mut f, Kind::Tcp);
    // SO_TIMESTAMPING: SOF_TIMESTAMPING_TX_SOFTWARE and _SOFTWARE.
    f.mem
        .write(GuestAddr(DATA + 0x80), &0x12u32.to_le_bytes())
        .unwrap();
    assert_eq!(f.ret(54, [from, 1, 37, DATA + 0x80, 4, 0]), 0);
    for _ in 0..3 {
        assert_eq!(send(&mut f, from, 1000), 1000);
        assert_eq!(receive_bytes(&mut f, to, 1000, 0), 1000);
    }
    assert!(meter.used() >= 3000, "{}", meter.used());
    // MSG_ERRQUEUE.
    let mut stamps = 0;
    while receive_bytes(&mut f, from, 0x1000, 0x2000) as i64 >= 0 {
        stamps += 1;
    }
    assert_eq!((stamps, meter.used()), (3, 0));
}

#[test]
fn a_wait_has_a_connection_try_again_once_memory_is_free() {
    let (mut f, _meter) = limited(&["127.0.0.1"], 4096);
    let (from, to) = connected(&mut f, Kind::Unix(1));
    let fd = f.ret(41, [2, 1 | NONBLOCK, 0, 0, 0, 0]);
    inet_address(&f, DATA + 0x100, [127, 0, 0, 1], 80);
    assert_eq!(
        f.ret(42, [fd, DATA + 0x100, 16, 0, 0, 0]),
        Errno(115).to_syscall_return()
    );
    struct Kicks(AtomicU64);
    impl paludarium_host::net::Driver for Kicks {
        fn kick(&self) {
            self.0.fetch_add(1, Ordering::SeqCst);
        }
    }
    let kicks = Arc::new(Kicks(AtomicU64::new(0)));
    let stream = f.host.streams.lock().unwrap()[0].clone();
    stream.set_driver(Arc::clone(&kicks) as Arc<dyn paludarium_host::net::Driver>);
    stream.connected(None);
    assert_eq!(send(&mut f, from, 1), 1);
    assert_eq!(stream.receive(&[7; 4096]), 0);
    // Another thread reads; this one is in a wait, which only looks at what
    // is due.
    let held = f.kernel.files.descriptor(to).unwrap().file;
    assert_eq!(held.read(&mut [0]), Ok(1));
    let before = kicks.0.load(Ordering::SeqCst);
    f.kernel.files.readiness.deadlines.run(|| None);
    assert_eq!(kicks.0.load(Ordering::SeqCst), before + 1);
    assert_eq!(stream.receive(&[7; 4096]), 4096);
}

#[test]
fn what_the_host_has_waits_for_room_under_the_memory_limit() {
    let (mut f, meter) = limited(&["127.0.0.1"], 8192);
    let fd = f.ret(41, [2, 1 | NONBLOCK, 0, 0, 0, 0]);
    inet_address(&f, DATA + 0x100, [127, 0, 0, 1], 80);
    assert_eq!(
        f.ret(42, [fd, DATA + 0x100, 16, 0, 0, 0]),
        Errno(115).to_syscall_return()
    );
    let stream = f.host.streams.lock().unwrap()[0].clone();
    stream.connected(None);
    // As much as fits, and nobody ends for the rest.
    let bytes = [7; 20_000];
    let mut given = 0;
    loop {
        let n = stream.receive(&bytes[given..]);
        if n == 0 {
            break;
        }
        given += n;
    }
    assert_eq!(given, 8192);
    assert_eq!(meter.used(), 8192);
    // A read makes room for as much.
    assert_eq!(receive_bytes(&mut f, fd, 0x1000, 0), 0x1000);
    assert_eq!(meter.used(), 0x1000);
    assert_eq!(stream.receive(&bytes[given..]), 0x1000);
    // The guest's own sends count beside what waits, and end it.
    assert!(send_ends(&mut f, fd, 1));
}

#[test]
fn what_nobody_sent_ends_nobody() {
    assert_eq!(
        socket_memory::for_nobody(socket_memory::over),
        Errno::ENOMEM
    );
    assert!(!socket_memory::take_over());
    assert_eq!(socket_memory::over(), Errno::ENOMEM);
    assert!(socket_memory::take_over());
    assert!(!socket_memory::take_over());
}

#[test]
fn a_send_of_the_session_before_ends_nobody_on_the_same_host_thread() {
    let (mut f, _meter) = limited(&[], PLENTY);
    let (from, _to) = connected(&mut f, KINDS[0]);
    // The process that sent it ended before it was told.
    assert_eq!(socket_memory::over(), Errno::ENOMEM);
    f.kernel.enter_thread(f.thread.tid);
    assert_eq!(
        f.next(SENDTO, [from, DATA + 0x1000, 1, 0, 0, 0]),
        Next::Resume
    );
}
