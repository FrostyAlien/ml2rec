"""Checks the code generated for the NV12 resampler in the unstripped Android libml2rec.so.

    python tools/check_android_lib.py [--ndk NDK | --objdump PATH] [LIB]

LIB defaults to native/build/android/libml2rec.so, which unity/build_native.sh leaves unstripped;
the kernels are local symbols, so check it before llvm-strip. The script disassembles it with
`llvm-objdump -d -C` and fails unless:
- every AVX2 kernel of Nv12Resampler (native/src/nv12.cpp) is present and uses YMM registers,
  which shows that -march=znver2 reached it;
- MediaCodecEncoder::fillInputWithResize (native/src/android/media_codec_encoder.cpp) is present;
- the resampler's hot functions contain no gather (microcoded on Zen 2), no vpmulld (two uops and
  ten cycles of latency on Zen 2) and no YMM register spilled to the stack and reloaded.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DEFAULT_LIB = REPO / "native/build/android/libml2rec.so"

ANON = "ml2rec::(anonymous namespace)::"
# The noinline kernels of nv12.cpp, one per instantiation. Their bodies differ, so ICF keeps all.
REQUIRED_KERNELS = [
    "boxRows<2u, false>(",
    "boxRows<2u, true>(",
    "boxRows<4u, false>(",
    "boxRows<4u, true>(",
    "addInterior<unsigned short>(",
    "addInterior<unsigned int>(",
    "emitQ7<false>(",
    "emitQ7<true>(",
    "horizontal4<false, false>(",
    "horizontal4<false, true>(",
    "horizontal4<true, false>(",
    "horizontal4<true, true>(",
]
REQUIRED_ENCODER = "MediaCodecEncoder::fillInputWithResize("
# Per-row and per-frame work, wherever inlining leaves it. Construction (Plan, Area) is cold.
HOT_KERNELS = [
    "boxRows",
    "boxPairs",
    "addInterior",
    "emitQ7",
    "emitWide",
    "horizontal4",
    "horizontal",
    "dotPair",
    "dot4x8",
    "loadPair",
]
HOT_MEMBERS = ["Plan::run<", "process(", "resizeToNv12(", "copyToNv12AndResize("]

HEADER = re.compile(r"^([0-9a-f]+) <(.+)>:$")
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\s+(.*)$")
STACK_SLOT = re.compile(r"^(-?(?:0x[0-9a-f]+|\d+))?\(%(rsp|rbp)\)$")
YMM = re.compile(r"%ymm\d+\b")


@dataclass
class Function:
    address: int
    names: list[str]
    lines: list[tuple[str, list[str]]] = field(default_factory=list)

    @property
    def name(self) -> str:
        return self.names[0]

    def matches(self, text: str) -> bool:
        return any(text in n for n in self.names)

    def is_hot(self) -> bool:
        return any(is_hot(n) for n in self.names)


def is_hot(name: str) -> bool:
    for kernel in HOT_KERNELS:
        if re.search(re.escape(ANON + kernel) + r"[<(]", name):
            return True
    if re.search(re.escape(ANON) + r"Plane<\w+>::read\(", name):
        return True
    return any(f"ml2rec::Nv12Resampler::{m}" in name for m in HOT_MEMBERS)


def split_operands(text: str) -> list[str]:
    """Splits AT&T operands on top-level commas, keeping `0x10(%rsp,%rax,4)` whole."""
    text = text.split("#", 1)[0].strip()
    text = re.sub(r"\s*<[^>]*>$", "", text)
    out = []
    depth = 0
    start = 0
    for i, c in enumerate(text):
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        elif c == "," and depth == 0:
            out.append(text[start:i].strip())
            start = i + 1
    if text[start:].strip():
        out.append(text[start:].strip())
    return out


def parse(listing: str) -> list[Function]:
    """The functions of an `llvm-objdump -d -C --no-show-raw-insn` listing. Symbols at one address
    (aliases, folded duplicates) share one body."""
    functions: list[Function] = []
    for line in listing.splitlines():
        header = HEADER.match(line.rstrip())
        if header:
            address = int(header.group(1), 16)
            if functions and functions[-1].address == address and not functions[-1].lines:
                functions[-1].names.append(header.group(2))
            else:
                functions.append(Function(address, [header.group(2)]))
            continue
        instruction = INSTRUCTION.match(line)
        if not instruction or not functions:
            continue
        parts = instruction.group(2).split(None, 1)
        if parts:
            operands = split_operands(parts[1]) if len(parts) > 1 else []
            functions[-1].lines.append((parts[0], operands))
    return functions


def uses_frame_pointer(f: Function) -> bool:
    head = f.lines[:8]
    for (m1, o1), (m2, o2) in zip(head, head[1:], strict=False):
        if m1.startswith("push") and o1 == ["%rbp"]:
            if m2.startswith("mov") and o2 == ["%rsp", "%rbp"]:
                return True
    return False


def stack_slot(operand: str, frame_pointer: bool) -> tuple[str, int] | None:
    m = STACK_SLOT.match(operand)
    if not m or (m.group(2) == "rbp" and not frame_pointer):
        return None
    return m.group(2), int(m.group(1) or "0", 0)


@dataclass
class Findings:
    gathers: list[str] = field(default_factory=list)
    mulld: list[str] = field(default_factory=list)
    spills: list[str] = field(default_factory=list)
    ymm_instructions: int = 0


def scan(f: Function) -> Findings:
    """Gathers, vpmulld, and YMM spills: stack slots written from a YMM register and read back by
    a YMM instruction, either a reload or a folded operand. A YMM store that fills a local array
    (the row pointers `horizontal` hands `horizontal4`) is never read back into YMM, so it does
    not count. %rbp is a stack base only in functions that set it up as the frame pointer."""
    found = Findings()
    frame_pointer = uses_frame_pointer(f)
    stored: dict[tuple[str, int], str] = {}
    reloaded: dict[tuple[str, int], str] = {}
    for mnemonic, operands in f.lines:
        text = f"{mnemonic} {', '.join(operands)}"
        has_ymm = any(YMM.search(o) for o in operands)
        if has_ymm:
            found.ymm_instructions += 1
        if mnemonic.startswith(("vpgather", "vgather")):
            found.gathers.append(text)
        if mnemonic == "vpmulld":
            found.mulld.append(text)
        if not has_ymm:
            continue
        last = stack_slot(operands[-1], frame_pointer)
        if mnemonic.startswith("vmov") and last and YMM.fullmatch(operands[0]):
            stored.setdefault(last, text)
            continue
        for operand in operands[:-1]:
            slot = stack_slot(operand, frame_pointer)
            if slot:
                reloaded.setdefault(slot, text)
    for slot in sorted(stored.keys() & reloaded.keys()):
        found.spills.append(f"{stored[slot]}  ...  {reloaded[slot]}")
    return found


def find_objdump(explicit: str | None, ndk: str | None) -> str:
    if explicit:
        return explicit
    if os.environ.get("LLVM_OBJDUMP"):
        return os.environ["LLVM_OBJDUMP"]
    ndk = ndk or os.environ.get("ANDROID_NDK")
    if ndk:
        for host in ("linux-x86_64", "darwin-arm64", "darwin-x86_64"):
            candidate = Path(ndk) / "toolchains/llvm/prebuilt" / host / "bin/llvm-objdump"
            if candidate.is_file() and os.access(candidate, os.X_OK):
                return str(candidate)
    found = shutil.which("llvm-objdump")
    if not found:
        sys.exit("llvm-objdump not found: pass --objdump or --ndk, or set ANDROID_NDK")
    return found


def check(functions: list[Function]) -> list[str]:
    errors = []
    for kernel in REQUIRED_KERNELS:
        matches = [f for f in functions if f.matches(ANON + kernel)]
        if not matches:
            errors.append(f"missing {ANON}{kernel}...); is the library stripped?")
        elif not any(scan(f).ymm_instructions for f in matches):
            errors.append(f"{ANON}{kernel}...) uses no YMM register: AVX2 is off")
    if not any(f.matches(REQUIRED_ENCODER) for f in functions):
        errors.append(f"missing {REQUIRED_ENCODER}...)")

    hot = [f for f in functions if f.is_hot()]
    print(f"{len(functions)} functions, {len(hot)} hot resampler functions:")
    for f in hot:
        found = scan(f)
        g, m, s = len(found.gathers), len(found.mulld), len(found.spills)
        ymm = f"{found.ymm_instructions}/{len(f.lines)}"
        print(f"  ymm {ymm:>11}  gather {g}  vpmulld {m}  spill {s}  {f.name}")
        errors += [f"gather in {f.name}: {i}" for i in found.gathers]
        errors += [f"vpmulld in {f.name}: {i}" for i in found.mulld]
        errors += [f"YMM spill in {f.name}: {i}" for i in found.spills]

    gathers = 0
    mulld = 0
    for f in functions:
        if not f.is_hot():
            found = scan(f)
            gathers += len(found.gathers)
            mulld += len(found.mulld)
    print(f"Elsewhere in the library (not checked): {gathers} gathers, {mulld} vpmulld")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("lib", nargs="?", type=Path, default=DEFAULT_LIB)
    parser.add_argument("--objdump", help="the llvm-objdump to use")
    parser.add_argument("--ndk", help="an Android NDK whose llvm-objdump to use")
    args = parser.parse_args()

    if not args.lib.is_file():
        sys.exit(f"{args.lib} not found: build it with unity/build_native.sh")
    objdump = find_objdump(args.objdump, args.ndk)
    command = [objdump, "-d", "-C", "--no-show-raw-insn", str(args.lib)]
    listing = subprocess.run(command, check=True, capture_output=True, text=True).stdout
    functions = parse(listing)
    if not functions:
        sys.exit(f"{objdump} printed no functions for {args.lib}")

    print(f"{args.lib} ({objdump})")
    errors = check(functions)
    if errors:
        print(f"\n{len(errors)} problem(s):", file=sys.stderr)
        for e in errors:
            print(f"  {e}", file=sys.stderr)
        return 1
    print("OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
