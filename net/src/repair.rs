//! Repairs lost packets without waiting for them to be sent again.
//!
//! A retransmission arrives a round trip late, and everything after the gap
//! waits with it. So a little parity follows each group of updates. Parity
//! travels in datagrams beside the ordinary QUIC streams, which still resend
//! whatever is missing. Repair only ever makes data arrive earlier.
//!
//! The covered bytes are laid out in rows. A lost packet is one unbroken
//! stretch of the stream. What fits into one packet is one row, and one parity
//! row makes up for it. Anything longer has rows of half a packet: a packet
//! then hits every column at most twice, wherever it started, and two parity
//! rows, together no longer than itself, make up for it. A row as long as a
//! packet would do too, but its parity needs a header and would not fit.
use std::collections::VecDeque;

/// The longest row. Leaves room for headers in the smallest QUIC packet.
pub const ROW: usize = 1100;
const ROWS: usize = 64;
const HEADER: usize = 16;
/// Earlier bytes a receiver keeps, so parity can refer back to them.
const KEEP: usize = ROW * ROWS * 2;

// GF(256) with the polynomial 0x11d.
const fn tables() -> ([u8; 512], [u8; 256]) {
    let (mut exp, mut log) = ([0u8; 512], [0u8; 256]);
    let (mut x, mut i) = (1usize, 0);
    while i < 255 {
        exp[i] = x as u8;
        exp[i + 255] = x as u8;
        log[x] = i as u8;
        x <<= 1;
        if x & 256 != 0 {
            x ^= 0x11d;
        }
        i += 1;
    }
    (exp, log)
}
static TABLES: ([u8; 512], [u8; 256]) = tables();
fn times(a: u8, b: u8) -> u8 {
    if a == 0 || b == 0 {
        0
    } else {
        TABLES.0[TABLES.1[a as usize] as usize + TABLES.1[b as usize] as usize]
    }
}
fn inverse(a: u8) -> u8 {
    TABLES.0[255 - TABLES.1[a as usize] as usize]
}
/// Every square part of this matrix can be inverted, so any mix of parity
/// rows repairs any mix of data rows.
fn weight(parity: usize, row: usize) -> u8 {
    inverse(parity as u8 ^ (16 + row) as u8)
}
fn add(to: &mut [u8], from: &[u8], factor: u8) {
    let mut product = [0u8; 256];
    for (value, p) in product.iter_mut().enumerate() {
        *p = times(value as u8, factor);
    }
    for (t, f) in to.iter_mut().zip(from) {
        *t ^= product[*f as usize];
    }
}

/// Parity rows worth sending after `packets` packets, when a share `loss` of
/// them goes missing.
pub fn spares(packets: usize, loss: f64) -> usize {
    if loss < 0.0005 {
        return usize::from(packets <= 2);
    }
    let most = packets.div_ceil(3).clamp(1, 12);
    for extra in 1..=most {
        // The chance that more packets vanish than there are spares.
        let n = packets + extra;
        let (mut term, mut fine) = ((1.0 - loss).powi(n as i32), 0.0);
        for k in 0..=extra {
            fine += term;
            term *= (n - k) as f64 / (k + 1) as f64 * loss / (1.0 - loss);
        }
        if 1.0 - fine < 0.02 {
            return extra;
        }
    }
    most
}

/// The sending side of one stream.
pub struct Guard {
    lane: u8,
    start: u64,
    recent: Vec<u8>,
    /// The most bytes of a stream that one packet carries now.
    piece: usize,
}
impl Guard {
    /// `offset` is how much of the stream was written before.
    pub fn new(lane: u8, offset: u64) -> Self {
        Self {
            lane,
            start: offset,
            recent: Vec::new(),
            piece: 1200,
        }
    }
    /// Packets grow once the path has proven to carry larger ones.
    pub fn pieces(&mut self, most: usize) {
        self.piece = most.clamp(1000, 2 * ROW);
    }
    fn half(&self) -> usize {
        self.piece.div_ceil(2)
    }
    pub fn wrote(&mut self, bytes: &[u8]) {
        self.recent.extend_from_slice(bytes);
        // Very large writes are for fast links. Cover the end of them.
        let most = self.half() * ROWS;
        if self.recent.len() > most {
            let extra = self.recent.len() - most;
            self.recent.drain(..extra);
            self.start += extra as u64;
        }
    }
    pub fn packets(&self) -> usize {
        self.recent.len().div_ceil(self.piece)
    }
    pub fn skip(&mut self) {
        self.start += self.recent.len() as u64;
        self.recent.clear();
    }
    /// Parity for everything written since the last call, enough for `spare`
    /// lost packets.
    pub fn parity(&mut self, spare: usize) -> Vec<Vec<u8>> {
        let len = self.recent.len();
        if len == 0 {
            return Vec::new();
        }
        let (row, each) = if len <= ROW.min(self.piece) {
            (len, 1)
        } else {
            (self.half(), 2)
        };
        let out = (0..(spare * each).min(16))
            .map(|index| {
                let mut packet = Vec::with_capacity(HEADER + row);
                packet.extend_from_slice(&[self.lane, index as u8]);
                packet.extend_from_slice(&(row as u16).to_be_bytes());
                packet.extend_from_slice(&(len as u32).to_be_bytes());
                packet.extend_from_slice(&self.start.to_be_bytes());
                packet.resize(HEADER + row, 0);
                for (k, data) in self.recent.chunks(row).enumerate() {
                    add(&mut packet[HEADER..], data, weight(index, k));
                }
                packet
            })
            .collect();
        self.skip();
        out
    }
}

struct Parity {
    start: u64,
    row: usize,
    len: usize,
    index: usize,
    data: Vec<u8>,
}

/// The receiving side: puts a stream back in order from pieces that arrive in
/// any order, with help from parity.
pub struct Rope {
    first: u64,
    bytes: Vec<u8>,
    /// Arrived ranges beyond the point of delivery, apart and in order.
    ranges: VecDeque<(u64, u64)>,
    done: u64,
    parity: VecDeque<Parity>,
    limit: usize,
    pub repaired: u64,
}
impl Rope {
    /// `limit` bounds what a sender can make us hold behind a gap.
    pub fn new(offset: u64, limit: usize) -> Self {
        Self {
            first: offset,
            bytes: Vec::new(),
            ranges: VecDeque::new(),
            done: offset,
            parity: VecDeque::new(),
            limit: limit + KEEP,
            repaired: 0,
        }
    }
    pub fn insert(&mut self, offset: u64, data: &[u8]) -> Result<(), &'static str> {
        self.place(offset, data)?;
        self.mend();
        Ok(())
    }
    fn place(&mut self, offset: u64, data: &[u8]) -> Result<(), &'static str> {
        let end = offset
            .checked_add(data.len() as u64)
            .ok_or("Invalid stream.")?;
        if end <= self.done || data.is_empty() {
            return Ok(());
        }
        let data = &data[self.done.saturating_sub(offset) as usize..];
        let offset = offset.max(self.done);
        let size = (end - self.first) as usize;
        if size > self.limit {
            return Err("Incoming data exceeded the session limit.");
        }
        if self.bytes.len() < size {
            self.bytes.resize(size, 0);
        }
        let at = (offset - self.first) as usize;
        self.bytes[at..at + data.len()].copy_from_slice(data);
        // Merge with every range this one touches.
        let (mut from, mut to) = (offset, end);
        let mut i = 0;
        while i < self.ranges.len() {
            let (a, b) = self.ranges[i];
            if b < from {
                i += 1;
            } else if a > to {
                break;
            } else {
                from = from.min(a);
                to = to.max(b);
                self.ranges.remove(i);
            }
        }
        self.ranges.insert(i, (from, to));
        Ok(())
    }
    /// Bytes that are next in order. Call `consume` for those that were used.
    pub fn ready(&self) -> &[u8] {
        match self.ranges.front() {
            Some((a, b)) if *a <= self.done => {
                &self.bytes[(self.done - self.first) as usize..(*b - self.first) as usize]
            }
            _ => &[],
        }
    }
    pub fn consume(&mut self, count: usize) {
        self.done += count as u64;
        if self.ranges.front().is_some_and(|r| r.1 <= self.done) {
            self.ranges.pop_front();
        }
        let old = (self.done - self.first) as usize;
        if old > 3 * KEEP {
            self.bytes.drain(..old - KEEP);
            self.first = self.done - KEEP as u64;
        }
    }
    /// Take in a parity datagram. One that is malformed is ignored.
    pub fn assist(&mut self, packet: &[u8]) {
        if packet.len() < HEADER {
            return;
        }
        let index = packet[1] as usize;
        let row = u16::from_be_bytes([packet[2], packet[3]]) as usize;
        let len = u32::from_be_bytes(packet[4..8].try_into().unwrap()) as usize;
        let start = u64::from_be_bytes(packet[8..16].try_into().unwrap());
        let end = start.saturating_add(len as u64);
        if index >= 16
            || row == 0
            || row > ROW
            || len < row
            || len > row * ROWS
            || packet.len() != HEADER + row
            || start < self.first
            || end <= self.done
            || (end - self.first) as usize > self.limit
        {
            return;
        }
        if self.parity.len() >= 32 {
            self.parity.pop_front();
        }
        self.parity.push_back(Parity {
            start,
            row,
            len,
            index,
            data: packet[HEADER..].to_vec(),
        });
        self.mend();
    }
    fn missing(&self, start: u64, end: u64) -> Vec<(u64, u64)> {
        let mut at = start.max(self.done);
        let mut gaps = Vec::new();
        for (a, b) in &self.ranges {
            if *a >= end {
                break;
            }
            if *a > at {
                gaps.push((at, *a));
            }
            at = at.max(*b);
        }
        if at < end {
            gaps.push((at, end));
        }
        gaps
    }
    fn mend(&mut self) {
        let mut i = 0;
        while i < self.parity.len() {
            let (start, row, len) = (self.parity[i].start, self.parity[i].row, self.parity[i].len);
            let end = start + len as u64;
            let gaps = if start < self.first {
                Vec::new()
            } else {
                self.missing(start, end)
            };
            if gaps.is_empty() {
                self.parity
                    .retain(|p| p.start != start || p.len != len || p.row != row);
                continue;
            }
            if let Some(found) = self.solve(start, row, len, &gaps) {
                for (offset, data) in found {
                    self.repaired += data.len() as u64;
                    let _ = self.place(offset, &data);
                }
                continue;
            }
            i += 1;
        }
    }
    fn solve(
        &self,
        start: u64,
        row: usize,
        len: usize,
        gaps: &[(u64, u64)],
    ) -> Option<Vec<(u64, Vec<u8>)>> {
        let mut rows: Vec<&Parity> = Vec::new();
        for p in &self.parity {
            if p.start == start
                && p.len == len
                && p.row == row
                && rows.iter().all(|r| r.index != p.index)
            {
                rows.push(p);
            }
        }
        // Columns between these points all miss the same data rows.
        let mut cuts = vec![0, row];
        for (a, b) in gaps {
            cuts.push((a - start) as usize % row);
            cuts.push((b - start) as usize % row);
        }
        cuts.sort_unstable();
        cuts.dedup();
        let mut found = Vec::new();
        for pair in cuts.windows(2) {
            let (left, right) = (pair[0], pair[1]);
            let lost: Vec<usize> = (0..len.div_ceil(row))
                .filter(|k| {
                    let at = start + (k * row + left) as u64;
                    gaps.iter().any(|(a, b)| *a <= at && at < *b)
                })
                .collect();
            if lost.is_empty() {
                continue;
            }
            if lost.len() > rows.len() {
                return None;
            }
            let used = &rows[..lost.len()];
            // What each parity row says once the data we have is taken out.
            let mut sums: Vec<Vec<u8>> = used
                .iter()
                .map(|p| {
                    let mut sum = p.data[left..right].to_vec();
                    for k in (0..len.div_ceil(row)).filter(|k| !lost.contains(k)) {
                        let from = k * row + left;
                        let to = (k * row + right).min(len);
                        if from < to {
                            let base = (start - self.first) as usize;
                            add(
                                &mut sum,
                                &self.bytes[base + from..base + to],
                                weight(p.index, k),
                            );
                        }
                    }
                    sum
                })
                .collect();
            let mut matrix: Vec<Vec<u8>> = used
                .iter()
                .map(|p| lost.iter().map(|k| weight(p.index, *k)).collect())
                .collect();
            for c in 0..lost.len() {
                let pivot = (c..lost.len()).find(|r| matrix[*r][c] != 0)?;
                matrix.swap(c, pivot);
                sums.swap(c, pivot);
                let scale = inverse(matrix[c][c]);
                for v in &mut matrix[c] {
                    *v = times(*v, scale);
                }
                for v in &mut sums[c] {
                    *v = times(*v, scale);
                }
                let (line, sum) = (matrix[c].clone(), sums[c].clone());
                for r in (0..lost.len()).filter(|r| *r != c) {
                    let factor = matrix[r][c];
                    if factor != 0 {
                        for (v, l) in matrix[r].iter_mut().zip(&line) {
                            *v ^= times(*l, factor);
                        }
                        add(&mut sums[r], &sum, factor);
                    }
                }
            }
            for (k, sum) in lost.iter().zip(sums) {
                let from = k * row + left;
                let size = (k * row + right).min(len).saturating_sub(from);
                found.push((start + from as u64, sum[..size].to_vec()));
            }
        }
        Some(found)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn noise(state: &mut u64) -> u64 {
        *state ^= *state << 13;
        *state ^= *state >> 7;
        *state ^= *state << 17;
        *state
    }
    fn take(rope: &mut Rope, out: &mut Vec<u8>) {
        let n = rope.ready().len();
        out.extend_from_slice(rope.ready());
        rope.consume(n);
    }

    #[test]
    fn any_packets_up_to_the_spare_count_can_vanish() {
        let mut seed = 7;
        for round in 0..400 {
            let offset = noise(&mut seed) % 5000;
            let before = noise(&mut seed) as usize % 3000;
            let len = 1 + noise(&mut seed) as usize % if round % 3 == 0 { 300 } else { 30_000 };
            let data: Vec<u8> = (0..before + len).map(|_| noise(&mut seed) as u8).collect();
            let mut guard = Guard::new(3, offset);
            guard.wrote(&data[..before]);
            guard.skip();
            guard.wrote(&data[before..]);
            let spare = 1 + noise(&mut seed) as usize % 4;
            let full = [1166, 1200, 1418, 1452][round % 4];
            guard.pieces(full);
            let each = if len > ROW { 2 } else { 1 };
            let mut parity = guard.parity(spare);
            assert_eq!(parity.len(), spare * each);
            let mut rope = Rope::new(offset, 1 << 20);
            let mut got = Vec::new();
            rope.insert(offset, &data[..before]).unwrap();
            take(&mut rope, &mut got);
            // QUIC cuts packets wherever it likes. Most are full, and larger
            // once it knows that the path carries them.
            let mut pieces = Vec::new();
            let mut at = before;
            while at < data.len() {
                let short = 300 + noise(&mut seed) as usize % 800;
                let n = if noise(&mut seed) % 4 == 0 { short } else { full };
                let n = n.min(data.len() - at);
                pieces.push((at, n));
                at += n;
            }
            let count = pieces.len();
            for _ in 0..spare.min(count) {
                if noise(&mut seed) % 4 == 0 && parity.len() > each {
                    for _ in 0..each {
                        let i = noise(&mut seed) as usize % parity.len();
                        parity.remove(i);
                    }
                } else {
                    let i = noise(&mut seed) as usize % pieces.len();
                    pieces.remove(i);
                }
                if pieces.is_empty() {
                    break;
                }
            }
            let lost = count - pieces.len();
            while !pieces.is_empty() || !parity.is_empty() {
                let pick = noise(&mut seed) as usize;
                if pieces.is_empty() || (!parity.is_empty() && pick % 5 == 0) {
                    rope.assist(&parity.swap_remove(pick % parity.len()));
                } else {
                    let (at, n) = pieces.swap_remove(pick % pieces.len());
                    rope.insert(offset + at as u64, &data[at..at + n]).unwrap();
                }
                take(&mut rope, &mut got);
            }
            assert_eq!(
                got.len(),
                data.len(),
                "round {round}: {lost} of {count} lost, {spare} spare"
            );
            assert_eq!(got, data);
            assert!(lost == 0 || rope.repaired > 0);
        }
    }
    #[test]
    fn retransmissions_fill_what_parity_cannot() {
        let data: Vec<u8> = (0..40_000u32).map(|i| (i * 31 >> 3) as u8).collect();
        let mut guard = Guard::new(1, 0);
        guard.wrote(&data);
        let parity = guard.parity(1);
        let mut rope = Rope::new(0, 1 << 20);
        rope.insert(0, &data[..1000]).unwrap();
        rope.insert(5000, &data[5000..]).unwrap();
        rope.assist(&parity[0]);
        assert_eq!(rope.ready().len(), 1000);
        rope.insert(1000, &data[1000..4500]).unwrap();
        // One short gap is left, which the parity row now covers.
        assert_eq!(rope.ready(), &data[..]);
        assert_eq!(rope.repaired, 500);
    }
    #[test]
    fn hostile_parity_and_gaps_are_bounded() {
        let mut seed = 99;
        let mut rope = Rope::new(0, 4096);
        for _ in 0..20_000 {
            let len = noise(&mut seed) as usize % 1200;
            let mut packet: Vec<u8> = (0..len).map(|_| noise(&mut seed) as u8).collect();
            if len >= HEADER && noise(&mut seed) % 2 == 0 {
                packet[2..4].copy_from_slice(&((len - HEADER) as u16).to_be_bytes());
                packet[4..8].copy_from_slice(&(noise(&mut seed) as u32 % 80_000).to_be_bytes());
                packet[8..16].copy_from_slice(&(noise(&mut seed) % 300_000).to_be_bytes());
            }
            rope.assist(&packet);
            let at = noise(&mut seed) % 4000;
            rope.insert(at, &packet[..len.min(60)]).unwrap();
        }
        assert!(rope.insert(1 << 30, &[1]).is_err());
        assert!(rope.insert(u64::MAX, &[1, 2]).is_err());
    }
    #[test]
    fn spares_follow_the_loss_rate() {
        assert_eq!(spares(1, 0.0), 1);
        assert_eq!(spares(20, 0.0), 0);
        assert_eq!(spares(1, 0.02), 1);
        assert!(spares(10, 0.02) <= 2);
        assert!(spares(20, 0.05) > spares(20, 0.01));
        assert!(spares(30, 0.3) <= 10);
    }
}
