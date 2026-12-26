//! The loops of a program, one in another, and an order to look at its
//! instructions in: what the verifier that Linux has after 7.4 needs before
//! its walk. Nothing calls it yet but its tests, as that verifier is not
//! written.
//!
//! Written from `Documentation/bpf/verifier.rst` of Linux master and from its
//! answers (the trials of 2026-12-26 on the daily build of 2026-12-25,
//! 258de9dd01ca), not from its code. The document asks for a weak topological
//! order: a reverse post order in which each loop is in one piece, so that
//! both ways of a branch come before where they meet, and a loop before what
//! is after it.
//!
//! The loops are found as Havlak found them (Nesting of Reducible and
//! Irreducible Loops, 1997): from the last instruction a walk comes to back
//! to the first, each that a later one leads back to is a header, and its
//! loop is what comes to those later ones without passing it, with a loop
//! found before taken as one.
use super::{Insn, unread};

/// The most loops one in another (`LOOP_STACK_SIZE`).
pub(super) const MOST_NESTED: u32 = 16;

const NONE: u32 = u32::MAX;

/// A loop, by the instruction each of its trips starts at.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) struct Loop {
    pub(super) header: usize,
    /// The header of the loop right around it.
    pub(super) outer: Option<usize>,
    /// How many loops it is in, itself among them.
    pub(super) depth: u32,
    /// The first instruction that leads back to the header.
    pub(super) back: usize,
    /// Whether an instruction of it leads out of it.
    pub(super) exits: bool,
    /// Whether it is entered elsewhere than at its header too, which
    /// [`Flow::order`] cannot put before all of it.
    pub(super) entered_within: bool,
}

/// How the instructions of a program follow each other. A
/// `BPF_LD_IMM64`'s second half is none of them.
pub(super) struct Flow {
    /// Those a way leads to, each function's together, in the order of
    /// the functions.
    pub(super) order: Vec<u32>,
    /// The loops, each after those it is in.
    pub(super) loops: Vec<Loop>,
    /// For each instruction the header of the innermost loop it is in, its
    /// own if it is one, or [`NONE`].
    innermost: Vec<u32>,
}

/// Where the instruction at `i` leads in its function: where it jumps, and
/// the next one.
fn ways(insns: &[Insn], i: usize) -> impl Iterator<Item = usize> {
    let (on, target) = unread::next(insns, i);
    let next = on.then_some(i + if insns[i].ldimm64() { 2 } else { 1 });
    let len = insns.len();
    [target, next]
        .into_iter()
        .flatten()
        .filter(move |&to| to < len)
}

/// A walk of the functions, down one way and then the other: `nodes` are the
/// instructions as it comes to them, and it is by their places there that
/// the others name one.
struct Walked {
    nodes: Vec<u32>,
    /// Where each instruction is in `nodes`, or [`NONE`].
    place: Vec<u32>,
    /// The last one come to before it turned back from each.
    last: Vec<u32>,
    /// In the order it turned back from them.
    done: Vec<u32>,
    /// How many were done after each function.
    ends: Vec<usize>,
}

impl Walked {
    fn new(insns: &[Insn], starts: &[usize]) -> Walked {
        let mut walked = Walked {
            nodes: Vec::with_capacity(insns.len()),
            place: vec![NONE; insns.len()],
            last: Vec::with_capacity(insns.len()),
            done: Vec::with_capacity(insns.len()),
            ends: Vec::with_capacity(starts.len()),
        };
        for &start in starts {
            walked.function(insns, start);
            walked.ends.push(walked.done.len());
        }
        walked
    }

    fn function(&mut self, insns: &[Insn], start: usize) {
        if self.place[start] != NONE {
            return;
        }
        let mut open = vec![(self.come_to(start), 0)];
        while let Some((node, taken)) = open.last_mut() {
            let (at, nth) = (*node, *taken);
            *taken += 1;
            match ways(insns, self.nodes[at as usize] as usize).nth(nth) {
                Some(to) if self.place[to] == NONE => open.push((self.come_to(to), 0)),
                Some(_) => {}
                None => {
                    self.last[at as usize] = self.nodes.len() as u32 - 1;
                    self.done.push(at);
                    open.pop();
                }
            }
        }
    }

    fn come_to(&mut self, insn: usize) -> u32 {
        let node = self.nodes.len() as u32;
        self.place[insn] = node;
        self.nodes.push(insn as u32);
        self.last.push(node);
        node
    }

    /// Whether the walk came to `node` by way of `from`, or it is that.
    fn below(&self, from: u32, node: u32) -> bool {
        from <= node && node <= self.last[from as usize]
    }
}

/// The loop that `node` was put in last, by its header, or itself:
/// `into` leads there, and is made shorter.
fn outermost(into: &mut [u32], mut node: u32) -> u32 {
    while into[node as usize] != node {
        let on = into[into[node as usize] as usize];
        into[node as usize] = on;
        node = on;
    }
    node
}

impl Flow {
    /// `starts` are where the functions begin, each jump staying in its own.
    pub(super) fn new(insns: &[Insn], starts: &[usize]) -> Flow {
        let walked = Walked::new(insns, starts);
        let nodes = walked.nodes.len();
        // Those that lead to each.
        let from = {
            let mut from = vec![Vec::new(); nodes];
            for (node, &insn) in walked.nodes.iter().enumerate() {
                for to in ways(insns, insn as usize) {
                    from[walked.place[to] as usize].push(node as u32);
                }
            }
            from
        };
        // The header of the loop right around each, but for a header its
        // own loop.
        let mut outer = vec![NONE; nodes];
        let mut header = vec![false; nodes];
        // How many loops are one in another from each header inwards.
        let mut height = vec![0u32; nodes];
        let mut entered: Vec<Vec<u32>> = vec![Vec::new(); nodes];
        let mut into: Vec<u32> = (0..nodes as u32).collect();
        for head in (0..nodes as u32).rev() {
            let mut body = Vec::new();
            for &node in &from[head as usize] {
                if !walked.below(head, node) {
                    continue;
                }
                header[head as usize] = true;
                let node = outermost(&mut into, node);
                if node != head && outer[node as usize] != head {
                    outer[node as usize] = head;
                    body.push(node);
                }
            }
            if !header[head as usize] {
                continue;
            }
            let (mut at, mut inner) = (0, 0);
            while let Some(&node) = body.get(at) {
                at += 1;
                inner = inner.max(height[node as usize]);
                let within = std::mem::take(&mut entered[node as usize]);
                // What leads back to a header is in its loop.
                let before = from[node as usize]
                    .iter()
                    .filter(|&&before| !walked.below(node, before));
                for &before in before.chain(&within) {
                    let before = outermost(&mut into, before);
                    if !walked.below(head, before) {
                        entered[head as usize].push(before);
                    } else if before != head && outer[before as usize] != head {
                        outer[before as usize] = head;
                        body.push(before);
                    }
                }
                entered[node as usize] = within;
            }
            height[head as usize] = inner + 1;
            // Such a way in is looked at again for each loop around: no more
            // of it once the program is refused for those.
            if inner >= MOST_NESTED {
                entered[head as usize].truncate(1);
            }
            for node in body {
                into[node as usize] = head;
            }
        }
        let mut flow = Flow {
            order: order(&walked, &outer, &header),
            loops: Vec::new(),
            innermost: vec![NONE; insns.len()],
        };
        let mut nth = vec![0; nodes];
        for (node, &insn) in walked.nodes.iter().enumerate() {
            let around = outer[node];
            let around = (around != NONE).then(|| nth[around as usize]);
            if header[node] {
                let outer = around.map(|around: usize| flow.loops[around]);
                nth[node] = flow.loops.len();
                let back = from[node].iter().filter(|&&n| walked.below(node as u32, n));
                flow.loops.push(Loop {
                    header: insn as usize,
                    outer: outer.map(|outer| outer.header),
                    depth: outer.map_or(1, |outer| outer.depth + 1),
                    back: back
                        .map(|&n| walked.nodes[n as usize])
                        .min()
                        .unwrap_or(insn) as usize,
                    exits: false,
                    entered_within: !entered[node].is_empty(),
                });
                flow.innermost[insn as usize] = insn;
            } else if let Some(around) = around {
                flow.innermost[insn as usize] = flow.loops[around].header as u32;
            }
        }
        flow.find_exits(insns, &nth, &walked);
        flow
    }

    /// Sets [`Loop::exits`], unless the program is refused for its loops one
    /// in another, which bounds the work for each way.
    fn find_exits(&mut self, insns: &[Insn], nth: &[usize], walked: &Walked) {
        if self.too_deep().is_some() {
            return;
        }
        let place = |insn: usize| nth[walked.place[insn] as usize];
        for &insn in &walked.nodes {
            for to in ways(insns, insn as usize) {
                let mut left = self.header(insn as usize);
                let mut kept = self.header(to);
                // Up from both to the loop that they share.
                while left != kept {
                    let depth =
                        |header: Option<usize>| header.map_or(0, |h| self.loops[place(h)].depth);
                    let (from, to) = (depth(left), depth(kept));
                    if from >= to
                        && let Some(header) = left
                    {
                        self.loops[place(header)].exits = true;
                        left = self.loops[place(header)].outer;
                    }
                    if to >= from
                        && let Some(header) = kept
                    {
                        kept = self.loops[place(header)].outer;
                    }
                }
            }
        }
    }

    /// The header of the innermost loop the instruction is in, itself if it
    /// is one.
    pub(super) fn header(&self, insn: usize) -> Option<usize> {
        let header = self.innermost[insn];
        (header != NONE).then_some(header as usize)
    }

    /// The first loop in more others than master takes, which it refuses
    /// with `E2BIG` and "Too many nested loops at" [`Loop::back`]. Which of
    /// several it names, and which way back, is not measured.
    pub(super) fn too_deep(&self) -> Option<&Loop> {
        self.loops.iter().find(|l| l.depth > MOST_NESTED)
    }

    /// The first loop that nothing leads out of, which master refuses with
    /// "loop at insn" [`Loop::header`] "never exits".
    pub(super) fn endless(&self) -> Option<&Loop> {
        self.loops.iter().find(|l| !l.exits)
    }
}

/// The instructions of [`Flow::order`]: in the order opposite to that the
/// walk turned back from them, but those of a loop right after its header.
fn order(walked: &Walked, outer: &[u32], header: &[bool]) -> Vec<u32> {
    let nodes = walked.nodes.len();
    let mut order = Vec::with_capacity(nodes);
    // What is right in each loop, a loop of those by its header.
    let (mut first, mut next) = (vec![NONE; nodes], vec![NONE; nodes]);
    let mut begin = 0;
    for &end in &walked.ends {
        let mut outside = NONE;
        for &node in &walked.done[begin..end] {
            let list = match outer[node as usize] {
                NONE => &mut outside,
                around => &mut first[around as usize],
            };
            next[node as usize] = std::mem::replace(list, node);
        }
        begin = end;
        let mut open = vec![outside];
        while let Some(node) = open.pop() {
            if node == NONE {
                continue;
            }
            order.push(walked.nodes[node as usize]);
            open.push(next[node as usize]);
            if header[node as usize] {
                open.push(first[node as usize]);
            }
        }
    }
    order
}

#[cfg(test)]
mod tests {
    use super::*;

    fn insn(code: u8, dst: u8, off: i16, imm: i32) -> Insn {
        Insn {
            code,
            dst,
            src: 0,
            off,
            imm,
        }
    }
    const MOV: Insn = Insn {
        code: 0xb7,
        dst: 0,
        src: 0,
        off: 0,
        imm: 0,
    };
    const EXIT: Insn = Insn { code: 0x95, ..MOV };
    /// `if r0 == 0` jumps by `off`, as in the assembler.
    fn jump_if(off: i16) -> Insn {
        insn(0x15, 0, off, 0)
    }
    fn goto(off: i16) -> Insn {
        insn(0x05, 0, off, 0)
    }

    /// The loops by what they are: among the instructions `on`, those that
    /// lead to each other, but not by way of the headers left out, are a
    /// loop, and its header is the first the walk comes to.
    fn by_definition(
        insns: &[Insn],
        place: &[u32],
        on: &[usize],
        headers: &mut Vec<usize>,
        found: &mut Vec<(usize, Vec<usize>)>,
    ) {
        let mut left = on.to_vec();
        while let Some(&one) = left.first() {
            let reach = |from: usize| {
                let mut seen = vec![false; insns.len()];
                let mut work = vec![from];
                while let Some(at) = work.pop() {
                    for to in ways(insns, at) {
                        if on.contains(&to) && !headers.contains(&to) && !seen[to] {
                            seen[to] = true;
                            work.push(to);
                        }
                    }
                }
                seen
            };
            let from_one = reach(one);
            let together: Vec<usize> = left
                .iter()
                .copied()
                .filter(|&other| from_one[other] && reach(other)[one])
                .collect();
            if together.is_empty() {
                left.retain(|&other| other != one);
                continue;
            }
            left.retain(|other| !together.contains(other));
            let header = *together.iter().min_by_key(|&&i| place[i]).unwrap();
            headers.push(header);
            by_definition(insns, place, &together, headers, found);
            headers.pop();
            found.push((header, together));
        }
    }

    /// Checks what [`Flow`] says of a program against what each word of it
    /// means. Whether it had a loop entered within.
    fn check(insns: &[Insn], starts: &[usize]) -> bool {
        let flow = Flow::new(insns, starts);
        let walked = Walked::new(insns, starts);
        let reached: Vec<usize> = walked.nodes.iter().map(|&i| i as usize).collect();
        let mut found = Vec::new();
        by_definition(insns, &walked.place, &reached, &mut Vec::new(), &mut found);
        found.sort_by_key(|&(header, _)| walked.place[header]);
        assert_eq!(
            flow.loops.iter().map(|l| l.header).collect::<Vec<_>>(),
            found.iter().map(|&(header, _)| header).collect::<Vec<_>>(),
            "{insns:?}"
        );
        let mut order: Vec<usize> = flow.order.iter().map(|&i| i as usize).collect();
        let at = |insn: usize| order.iter().position(|&i| i == insn).unwrap();
        for (l, (header, body)) in flow.loops.iter().zip(&found) {
            let around = found.iter().filter(|(_, b)| b.contains(header));
            assert_eq!(l.depth as usize, around.clone().count());
            let outer = around.filter(|(h, _)| h != header);
            let outer = outer.min_by_key(|(_, b)| b.len()).map(|&(h, _)| h);
            assert_eq!(l.outer, outer);
            let leaves = |&i: &usize| ways(insns, i).any(|to| !body.contains(&to));
            assert_eq!(l.exits, body.iter().any(leaves), "{insns:?} {l:?}");
            let back = |&&i: &&usize| ways(insns, i).any(|to| to == *header);
            assert_eq!(l.back, *body.iter().filter(back).min().unwrap());
            let enters = |&i: &usize| {
                !body.contains(&i) && ways(insns, i).any(|to| to != *header && body.contains(&to))
            };
            assert_eq!(
                l.entered_within,
                reached.iter().any(enters),
                "{insns:?} {l:?}"
            );
            // In one piece, its header first.
            let places: Vec<usize> = body.iter().map(|&i| at(i)).collect();
            let first = *places.iter().min().unwrap();
            assert_eq!(first, at(*header));
            assert_eq!(places.iter().max().unwrap() - first + 1, body.len());
        }
        for &i in &reached {
            let inner = found.iter().filter(|(_, b)| b.contains(&i));
            let inner = inner.min_by_key(|(_, b)| b.len()).map(|&(h, _)| h);
            assert_eq!(flow.header(i), inner);
            for to in ways(insns, i) {
                // An instruction comes before those it leads to, but where
                // it leads back to a header, or into a loop past its header.
                let right = at(i) < at(to)
                    || found.iter().any(|(h, b)| *h == to && b.contains(&i))
                    || found
                        .iter()
                        .any(|(h, b)| *h != to && b.contains(&to) && !b.contains(&i));
                assert!(right, "{insns:?} {i} {to} {order:?}");
            }
        }
        order.sort_unstable();
        let mut reached = reached;
        reached.sort_unstable();
        assert_eq!(order, reached);
        flow.loops.iter().any(|l| l.entered_within)
    }

    #[test]
    fn a_loop_comes_before_what_is_after_it() {
        // A loop with a way out in its middle, to what is before the
        // rest of the loop in the program.
        let p = [MOV, jump_if(2), MOV, EXIT, MOV, goto(-5)];
        check(&p, &[0]);
        let flow = Flow::new(&p, &[0]);
        assert_eq!(flow.order, [0, 1, 4, 5, 2, 3]);
        assert_eq!(flow.header(4), Some(1));
        assert_eq!(flow.header(2), None);
        assert_eq!((flow.endless(), flow.too_deep()), (None, None));
        // Both ways of a branch, then where they meet.
        let p = [jump_if(2), MOV, goto(1), MOV, EXIT];
        assert_eq!(Flow::new(&p, &[0]).order, [0, 1, 2, 3, 4]);
        // A BPF_LD_IMM64 is one instruction, and each function by itself.
        let wide = [insn(0x18, 0, 0, 0), insn(0, 0, 0, 0)];
        let p = [wide[0], wide[1], EXIT, MOV, jump_if(-2), EXIT];
        let flow = Flow::new(&p, &[0, 3]);
        assert_eq!(flow.order, [0, 2, 3, 4, 5]);
        assert_eq!(flow.loops[0].header, 3);
    }

    /// Master's answers of 2026-12-26 (258de9dd01ca): the loop it names, and
    /// that these are refused before any instruction is counted.
    #[test]
    fn a_loop_nothing_leads_out_of_is_told_by_its_header() {
        let call = insn(0x85, 0, 0, 7);
        let flow = Flow::new(&[call, goto(-2)], &[0]);
        assert_eq!(flow.endless().map(|l| l.header), Some(0));
        // A way out that no value takes is one here.
        let flow = Flow::new(&[MOV, MOV, jump_if(-2), EXIT], &[0]);
        assert_eq!(flow.endless(), None);
    }

    /// `n` loops one in another, as the guest that was measured has them.
    fn nested(n: usize) -> Vec<Insn> {
        let call = insn(0x85, 0, 0, 7);
        let mut p = vec![call; n];
        for k in 0..n {
            p.extend([call, jump_if(-4 * k as i16 - 3), MOV]);
        }
        p.push(EXIT);
        p
    }

    /// The same: 16 are taken, and "Too many nested loops at 18" and "at 22".
    #[test]
    fn sixteen_loops_may_be_one_in_another() {
        for (n, back) in [(15, None), (16, None), (17, Some(18)), (18, Some(22))] {
            let flow = Flow::new(&nested(n), &[0]);
            assert_eq!(flow.loops.len(), n);
            assert_eq!(flow.too_deep().map(|l| l.back), back);
        }
        check(&nested(4), &[0]);
    }

    #[test]
    fn the_loops_of_random_programs_are_those_the_word_means() {
        let mut seed = 1u64;
        let mut random = |n: usize| {
            seed = seed.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1);
            (seed >> 33) as usize % n
        };
        let mut within = 0;
        for _ in 0..3_000 {
            let len = 3 + random(14);
            // Some with a second function, which no jump goes to or leaves.
            let second = if random(3) == 0 {
                1 + random(len - 2)
            } else {
                len
            };
            let p: Vec<Insn> = (0..len)
                .map(|i| {
                    let (from, to) = if i < second {
                        (0, second)
                    } else {
                        (second, len)
                    };
                    let off = (from + random(to - from)) as i16 - i as i16 - 1;
                    match random(6) {
                        _ if i + 1 == to => EXIT,
                        0..=2 => jump_if(off),
                        3 => goto(off),
                        _ => MOV,
                    }
                })
                .collect();
            let starts = [0, second];
            let functions = if second < len { 2 } else { 1 };
            within += usize::from(check(&p, &starts[..functions]));
        }
        assert!(within > 300, "{within}");
    }

    /// The worst programs known are done in no time, however long: loops one
    /// in another, each entered within too, and a long loop.
    #[test]
    fn a_long_program_is_soon_looked_through() {
        let started = std::time::Instant::now();
        let n = 8_000;
        let deep = Flow::new(&nested(n), &[0]);
        assert_eq!(deep.loops.len(), n);
        // Ways to all their insides from before the loops, which the walk
        // comes to after them.
        let mut p = vec![jump_if(n as i16); n + 1];
        p.extend(nested(n));
        let deep = Flow::new(&p, &[0]);
        assert_eq!(deep.loops.len(), n);
        assert!(deep.too_deep().is_some());
        assert!(deep.loops[1..].iter().all(|l| l.entered_within));
        let mut p = vec![MOV; 999_997];
        p.extend([insn(0x15, 0, 0, 0), insn(0x06, 0, 0, -999_999), EXIT]);
        assert_eq!(Flow::new(&p, &[0]).loops.len(), 1);
        assert!(started.elapsed().as_secs() < 20, "{:?}", started.elapsed());
    }
}
