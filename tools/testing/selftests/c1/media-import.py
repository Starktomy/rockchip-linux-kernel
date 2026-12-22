#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""C1 ARM64: import private DMA buffers, without rendering or codec jobs."""

import ctypes
import fcntl
import json
import mmap
import os
import struct
from contextlib import ExitStack, contextmanager
from pathlib import Path

HEAPS = ("system", "system-uncached", "system-dma32", "system-uncached-dma32",
         "cma", "cma-uncached")
PAGES = 283
SIZE = PAGES * 4096


@contextmanager
def device(path, flags=os.O_RDWR):
    fd = os.open(path, flags | os.O_CLOEXEC)
    try:
        yield fd
    finally:
        os.close(fd)


def command(fd, family, nr, payload, *, readback=False, size=None):
    # asm-generic ioctl layout. MPP encodes sizeof(u32), not sizeof(request).
    code = ((3 if readback else 1) << 30 | (size or len(payload)) << 16 |
            ord(family) << 8 | nr)
    return fcntl.ioctl(fd, code, payload)


def mpp(fd, op, value):
    data = ctypes.c_uint32(value)
    request = struct.pack("=IIIIQ", op, 0, 4, 0, ctypes.addressof(data))
    command(fd, "v", 1, request, size=4)
    return data.value


def drm_name(fd):
    name = ctypes.create_string_buffer(64)
    version = struct.pack("=iii4x6Q", 0, 0, 0, len(name), ctypes.addressof(name), 0, 0, 0, 0)
    command(fd, "d", 0, version, readback=True)
    return name.value.decode("ascii")


def drm_import(stack, fd, buf):
    prime = command(fd, "d", 0x2e, struct.pack("=IIi", 0, 0, buf), readback=True)
    handle = struct.unpack("=IIi", prime)[0]
    stack.callback(command, fd, "d", 9, struct.pack("=II", handle, 0))


def mali_import(stack, fd, buf):
    # CSF UK 1.18: import an owned UMM fd for GPU read, then release the
    # pending cookie before mmap. No GPU VA mapping or job is requested.
    handle = ctypes.c_int(buf)
    data = struct.pack("=QQII", 1 << 2, ctypes.addressof(handle), 2, 0)
    result = command(fd, chr(0x80), 22, data, readback=True)
    flags, cookie, pages = struct.unpack("=QQQ", result)
    stack.callback(command, fd, chr(0x80), 7, struct.pack("=Q", cookie))
    if pages != PAGES or not flags & (1 << 14):
        raise ValueError("unexpected Mali import size or mapping mode")


def cpu(buf, pattern, write):
    # Separate mappings and cache synchronization on both sides of import.
    with mmap.mmap(buf, SIZE, flags=mmap.MAP_SHARED) as view:
        mode = 2 if write else 1
        command(buf, "b", 0, struct.pack("=Q", mode))
        try:
            if write:
                view[:] = pattern
            elif view[:] != pattern:
                raise ValueError("buffer contents changed")
        finally:
            command(buf, "b", 0, struct.pack("=Q", mode | 4))


def probe(heap, drm, codecs, gpu):
    with device("/dev/dma_heap/" + heap, os.O_RDONLY) as ctl:
        req = struct.pack("=QIIQ", SIZE, 0, os.O_RDWR | os.O_CLOEXEC, 0)
        buf = struct.unpack("=QIIQ", command(ctl, "H", 0, req, readback=True))[1]
    stage = "CPU write"
    with ExitStack() as owned:
        owned.callback(os.close, buf)
        try:
            pattern = bytes(range(256)) * (SIZE // 256)
            cpu(buf, pattern, True)
            with ExitStack() as imports:
                for stage, fd in drm.items():
                    drm_import(imports, fd, buf)
                for stage, fd in codecs.items():
                    mpp(fd, 0x401, buf)
                    imports.callback(mpp, fd, 0x402, buf)
                stage = "Mali UMM"
                mali_import(imports, gpu, buf)
                stage = "release imports"
            stage = "CPU readback"
            cpu(buf, pattern, False)
        except (OSError, ValueError) as error:
            return dict(ok=False, stage=stage, error=str(error))
    return dict(ok=True)


def run():
    if os.uname().machine != "aarch64" or struct.calcsize("P") != 8 or os.sysconf("SC_PAGE_SIZE") != 4096:
        raise SystemExit("C1 with ARM64 LP64 and 4 KiB pages required")
    with ExitStack() as stack:
        drm = {}
        for path in sorted(Path("/dev/dri").glob("renderD[0-9]*")):
            fd = stack.enter_context(device(path))
            drm[f"{path.name}:{drm_name(fd)}"] = fd
        if not drm:
            raise ValueError("no DRM render nodes")
        gpu = stack.enter_context(device("/dev/mali0"))
        version = struct.pack("=HH", 1, 18)
        if command(gpu, chr(0x80), 52, version, readback=True) != version:
            raise ValueError("Mali CSF UK 1.18 unavailable")
        command(gpu, chr(0x80), 1, struct.pack("=I", 2))  # submission disabled
        codecs = {}
        for name, index in (("RKVDEC", 9), ("RKVENC", 16)):
            fd = stack.enter_context(device("/dev/mpp_service"))
            mask = mpp(fd, 0, 0)
            if not mask & (1 << index):
                raise ValueError(f"{name} unavailable")
            mpp(fd, 0x100, index)
            codecs[name] = fd
        results = {heap: probe(heap, drm, codecs, gpu) for heap in HEAPS}
        return dict(release=Path("/proc/sys/kernel/osrelease").read_text().strip(),
                    pages=PAGES, renderNodes=list(drm), mppSupport=f"0x{mask:08x}",
                    clients=list(codecs), mali="CSF 1.18 UMM pending import/free",
                    jobsSubmitted=False, heaps=results, ok=all(v["ok"] for v in results.values()))


if __name__ == "__main__":
    report = run()
    print(json.dumps(report))
    if not report["ok"]:
        raise SystemExit(1)
