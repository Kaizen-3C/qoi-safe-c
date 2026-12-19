# qoi-safe-c

[![CI — cross-arch + big-endian](https://github.com/Kaizen-3C/qoi-safe-c/actions/workflows/ci.yml/badge.svg)](https://github.com/Kaizen-3C/qoi-safe-c/actions/workflows/ci.yml)

**Three roads to a memory-safe QOI decoder — and what each costs.** This repo walks two of them, from
the same C source, and proves both match the reference — byte for byte — with one command.

[QOI](https://qoiformat.org/) is a small, fast, lossless image format. Because it's tiny and its spec
is stable, it has become a natural yardstick for *how* you make a decoder of untrusted input
memory-safe. There are (at least) three strategies:

| Strategy | Public exemplar | The guarantee | What it costs |
|---|---|---|---|
| **Rewrite to Ada + prove it** | [`qoi-spark`](https://github.com/Fabien-Chouteau/qoi-spark) | SPARK proof of **absence of run-time errors** | new language (Ada) + a formal-methods toolchain |
| **Rewrite to safe Rust** | [`qoi-rust`](https://github.com/aldanor/qoi-rust) | memory safety from the type system | new language + ecosystem |
| **Stay in C, harden in place** | *this repo* | spatial memory safety, behaviour-identical to the reference | no rewrite — same language, team, build |

This repo implements **two** of these roads itself — a safe-Rust port (`rust/`) *and* a hardened-C
decoder (`src/qoi_safe.c`) — and `make check` proves **both** are byte-for-byte identical to the
reference C decoder over the same valid + adversarial corpus:

```
safe-C : PASS -- 5290/5290 files, 15870 decode-cases, byte-identical to reference, sanitizer-clean
Rust   : PASS -- 5290/5290 files, 15870 decode-cases, byte-identical to reference
```

And "byte-identical" isn't only true on one machine: CI re-runs the differential on **x86-64, ARM64, and
big-endian s390x** (the last under QEMU) — so a port that quietly assumed host byte order would fail *here*,
not in production. See [`.github/workflows/ci.yml`](.github/workflows/ci.yml).

## What we claim — and what we don't

> **We claim only two things, and both are re-provable by `make check`:**
> 1. **Equivalence** — our Rust and safe-C decoders produce byte-identical output to the reference C
>    decoder on every input in the corpus (valid and hostile), and return on exactly the same inputs.
> 2. **Memory safety** — no out-of-bounds access: the C decoders are clean under AddressSanitizer +
>    UndefinedBehaviorSanitizer here; the Rust decoder is `#![forbid(unsafe_code)]`.
>
> **We do not claim performance or idiomatic superiority.** For a fast, idiomatic, hand-written Rust
> QOI codec, use [`qoi-rust`](https://github.com/aldanor/qoi-rust). Our Rust port exists to show the
> *same source, shown byte-identical to the reference over the corpus, in a second target language* —
> not to win a benchmark.

This is the point: the value isn't "we wrote a decoder," it's a **re-runnable proof that the decoder is
equivalent and safe** — the same proof, whichever target language you migrate to.

## An honest starting point

The reference decoder ([`phoboslab/qoi`](https://github.com/phoboslab/qoi), the single-file `qoi.h`) is
**already memory-safe** on adversarial input. We checked before writing a line: 3.16M structure-aware
executions plus a raw-file pass under AddressSanitizer, zero crashes. Its safety rests on three
*global, implicit* invariants — 8 bytes of read padding, a 400-million-pixel cap that interacts with
the platform `int` width to prevent an overflow, and up-front header validation.

So this is **not** a "we found a scary bug" project. What our decoders add is narrower and, we think,
more useful:

- **Local auditability (the safe-C decoder).** The reference is safe only if you hold all three global
  invariants in your head at once. `src/qoi_safe.c` makes every bound **explicit at the point of use** —
  a bounds-checked read cursor (so an over-read can't dereference out of range even if a caller lies
  about the size or drops the padding), an explicit width-independent overflow guard, an asserted write
  bound. You verify safety line by line, not by a whole-file argument.
- **A second migration target (the Rust decoder), shown byte-identical over the same corpus.** The same
  logic in `#![forbid(unsafe_code)]` Rust, held to the same byte-identity contract.
- **A re-runnable proof.** `make check` rebuilds the C decoders under ASan **and** UBSan, regenerates a
  valid + hostile corpus, and asserts both decoders are byte-for-byte identical to the reference.

Scope is **spatial** safety (no out-of-bounds access). The decoders own a single allocation and return
it; temporal safety (use-after-free of that buffer) is the caller's and is not claimed here. Decoder
only — the decoder is the untrusted-input surface where memory safety is the whole game.

## Reproduce

```sh
make check          # build the C decoders under ASan/UBSan + the Rust decoder; diff both vs the reference
make bench          # decode throughput: reference C vs safe-C vs Rust (see Performance)
make fuzz T=180     # structure-aware libFuzzer soak on the safe-C decoder (needs clang)
```

`make check` needs clang (or another compiler named with `CC=`, e.g. `make check CC=gcc`), `cargo`,
and ASan/UBSan. It prints one `PASS` line per
track, or the first divergence and a non-zero exit. Those two lines are the whole claim — and you can
re-run them.

### What the corpus covers

`test/gen_corpus.c` writes 5290 files (758 valid, 4532 hostile), and each is decoded three ways (file
channels, forced 3, forced 4): 15870 decode-cases. Everything is deterministic; the widened part draws from
one fixed-seed PRNG, one draw per statement, so the result does not depend on the compiler's evaluation order.
`make check` and `make check-c` fail unless the generated corpus matches the file count and digest pinned in
`test/corpus.sha256` (`test/check_corpus.sh`), and every file in `valid/` must decode in the reference.

(Until 2026-12-18 two draws sat inside one function call's arguments, whose order C leaves unspecified: gcc on
x86-64 generated 5352 files instead of 5290, and the run still passed because nothing pinned the corpus. Each
run was a valid differential over what it generated; the published counts held only for clang and some
targets. Both gaps are closed.)

**Hand-made (the original 22 files, unchanged).** `corpus/valid/` holds roundtrip-encoded QOI (gradient,
RLE-heavy solid, index-reuse, 1×1). `corpus/hostile/` holds: truncated header · truncated chunk stream ·
missing end-padding · width×height overflow · zero dimensions · bad channel counts (0/1/2/5/255) · bad
colorspace · bad magic · max-count run on a 1-pixel image · RGBA/LUMA opcodes placed at the last byte before
the padding (maximal read overshoot) · one of every opcode.

**Widened (files named `w_*`).**

- *Valid, encoded by the reference encoder:* a size grid (1×1, 1×N and N×1 around the 62-pixel run limit,
  primes, up to 256×256 and 1000×1) × 3 and 4 channels × seven content styles chosen to drive each op —
  noise (RGB/RGBA), small steps (DIFF/LUMA), palettes of up to 95 colours (INDEX, including hash-slot
  collisions), runs (lengths 61–64, 123–125 and random, crossing row ends and reaching the last pixel),
  varying alpha, values near 0/255 so deltas wrap, and mixed rows — over both colorspace bytes; 200 more at
  random sizes; a run of exactly L pixels for L = 1–64, 120–130, 185–190 and 1000, mid-image and to the end;
  and larger images (1024×1024, 2048×2048, 4000×3, 3×4000).
- *Hand-made op streams:* every DIFF byte, every LUMA first byte against every second byte, every INDEX
  slot on an empty and a filled table, every RUN length byte.
- *Damaged valid files:* five base files cut at every offset (the first 1200 for the largest), every
  third cut again with a fresh end marker; 300 single-bit flips per base file (every header bit, then
  seeded offsets); and seeded byte overwrites.
- *Random chunk streams* behind a valid header, with the end marker present or missing.
- *Header sweeps:* channel and colorspace bytes, magic corruption, and width/height at and around the
  400-million-pixel cap — including high-bit and all-ones dimensions, and two accepted near-cap headers
  (20000×19999 and 1×399999999) that make every decoder fill a buffer of over a gigabyte.
- *Tails:* trailing data after the last pixel, an end marker planted mid-stream, padding missing, short or
  wrong.

Not covered by the harness: a desired-channels argument other than 0, 3 or 4 (all three decoders reject it
before reading the input), and a caller passing a `size` larger than the real buffer (the reference has no
defined behaviour to compare against there).

## Performance

Faithful translation first: the decoders match the reference's *output*; matching its *speed* is a
separate axis, and beating it (hand-tuning, idiomatic rewrites) is a deliberate optimization phase, not
part of the safety-preserving translation. `make bench` measures decode throughput (`-O2`/release, no
sanitizers) on a 1024×1024 near-incompressible image — a worst case where almost every pixel is a full
chunk:

| decoder | throughput | vs reference |
|---|---|---|
| reference C | ~440 Mpx/s | baseline |
| safe-C (every access bounds-checked) | ~350 Mpx/s | ~79% |
| Rust (`#![forbid(unsafe_code)]`) | ~340 Mpx/s | ~76% |

(Absolute numbers are machine-dependent — run `make bench` on your own box.) The ~20% is the honest cost
of local bounds-checking without a rewrite. For a hand-tuned Rust QOI codec that *beats* the reference C,
see [`qoi-rust`](https://github.com/aldanor/qoi-rust) — that's the optimization road; ours is the
faithful-and-safe one.

## Layout

```
vendor/qoi.h        reference decoder (phoboslab/qoi, MIT), unmodified — see THIRD_PARTY.md
src/original.c      thin wrapper exposing the reference decoder for the harness
src/qoi_safe.[ch]   the hardened-C decoder
rust/               the safe-Rust decoder (#![forbid(unsafe_code)]), driven as a subprocess
test/differential.c reference vs safe-C vs Rust, byte-identical over the corpus (ASan/UBSan)
test/fuzz_safe.c    structure-aware libFuzzer target on the safe-C decoder
test/bench.c        decode-throughput benchmark (reference C vs safe-C; Rust via qoi_rs --bench)
test/gen_corpus.c   deterministic valid + hostile corpus generator
```

## The safe-C hardening, specifically

Four changes, each replacing a global implicit invariant with a local explicit check, none of which
alters observable behaviour (that's what `make check` proves):

- **H1 — bounds-checked read cursor.** Every byte read goes through a reader that returns 0 and flags
  `ok = 0` past the end instead of dereferencing. Over-read becomes structurally impossible, no longer
  dependent on the reference's 8-byte read padding.
- **H2 — explicit overflow guard.** The pixel count is computed in a width-independent wide type with an
  explicit allocation-size guard, rather than relying on the 400M cap interacting with the range of
  `int`.
- **H3 — asserted write bound.** Every store into the output buffer is guarded by an assertion of its
  bound.
- **H4 — header validation unchanged.** The reference's reject set is reproduced exactly, so the safe
  decoder returns `NULL` on precisely the same inputs. The Rust port applies the same four.

---

### Related — Kaizen-3C: migration with the proof attached

- **[bzip2-safe-rs](https://github.com/Kaizen-3C/bzip2-safe-rs)** — bzip2 1.0.8 in Rust with zero `unsafe`
  code, byte-for-byte identical to the C reference over 265 commands, including malformed streams, with a
  single `make check`.
- **[libtiff-rs](https://github.com/Kaizen-3C/libtiff-rs)** — libtiff's TIFF decode path in Rust,
  `unsafe` forbidden crate-wide: TIFF files decode to the same pixel bytes as the C library, re-checked in
  public CI.

*Kaizen-3C LLC migrates critical C libraries to memory-safe Rust or hardened C, and delivers evidence —
re-runnable by the customer — that the new code behaves exactly like the old. contact@kaizen-3c.dev*
