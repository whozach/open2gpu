"""Open2GPU: reader for the live frame ring (core/metrics/frame_ring.h, docs/frame-feed.md),
with the frame CSV as fallback. Standard library only; reads files, never writes them.

    feed = FrameFeed(ring_path, csv_path)
    for r in feed.poll():          # FeedRecord(frame, present_ns, gpu, present_call_ns, gpu_done_ns, copy_ns)
        ...
    feed.source                    # "ring", "csv" or "none"

Optional values the writer did not set are None ("not measured"). The ring protocol: a record i
is taken only if its slot's sequence number reads 2*i+2 before and after copying it; otherwise it
was torn or overwritten and is counted in `lost`. A writer restart is followed both ways the
writer makes one: a new file renamed over the path (Linux) or the same file re-initialised in place
(Windows: magic 0 while it is set up, then a new generation). Runs on Linux and Windows (no pread,
mmap with access=). Display only: nothing here feeds pacing.
SPDX-License-Identifier: MIT
"""
import mmap
import os
import stat
import struct
from dataclasses import dataclass
from typing import Optional

MAGIC = struct.unpack("<Q", b"O2GFEED1")[0]
VERSION = 1
RECORD_SIZE = 64
HEADER_SIZE = 64
MAX_SLOTS = 1 << 22
F_PRESENT_CALL, F_GPU_DONE, F_COPY = 1, 2, 4
_SLOT = struct.Struct("<QQqqqqqQ")   # seq, frame, present, gpu, present call, gpu done, copy, fields
_U64 = struct.Struct("<Q")
_HDR = struct.Struct("<QQQQQ")       # magic, version | record size << 32, slots, generation, write count


@dataclass
class FeedRecord:
    frame: int
    present_ns: int
    gpu: int = -1
    present_call_ns: Optional[int] = None
    gpu_done_ns: Optional[int] = None
    copy_ns: Optional[int] = None


class RingReader:
    """Polls one ring file. state: "ok", "missing" or "invalid"."""

    def __init__(self, path):
        self.path = path
        self.state = "missing"
        self.lost = 0
        self.restarts = 0
        self.next = 0
        self._mm = None
        self._slots = 0
        self._gen = 0
        self._id = None
        self._seen = False   # a ring was mapped before: the next one is a restart
        self._map()

    def _unmap(self):
        if self._mm is not None:
            self._mm.close()
        self._mm = None

    def _map(self):
        self._unmap()
        try:
            fd = os.open(self.path, os.O_RDONLY | getattr(os, "O_CLOEXEC", 0) | getattr(os, "O_BINARY", 0))
        except FileNotFoundError:
            self.state = "missing"
            return False
        except OSError:
            self.state = "invalid"
            return False
        try:
            st = os.fstat(fd)
            if not stat.S_ISREG(st.st_mode) or st.st_size < HEADER_SIZE:
                self.state = "invalid"
                return False
            head = os.read(fd, _HDR.size)
            if len(head) != _HDR.size:
                self.state = "invalid"
                return False
            magic, ver, slots, _gen, _count = _HDR.unpack(head)
            if (magic != MAGIC or (ver & 0xFFFFFFFF) != VERSION or (ver >> 32) != RECORD_SIZE
                    or not 0 < slots <= MAX_SLOTS or st.st_size < HEADER_SIZE + slots * RECORD_SIZE):
                self.state = "invalid"
                return False
            self._mm = mmap.mmap(fd, HEADER_SIZE + slots * RECORD_SIZE, access=mmap.ACCESS_READ)
        except (OSError, ValueError):
            self.state = "invalid"
            return False
        finally:
            os.close(fd)
        # An in-place restart may have begun since the header was read: only a complete ring with that slot count.
        if _U64.unpack_from(self._mm, 0)[0] != MAGIC or _U64.unpack_from(self._mm, 16)[0] != slots:
            self._unmap()
            self.state = "invalid"
            return False
        self._slots = slots
        self._gen = _U64.unpack_from(self._mm, 24)[0]
        self._id = (st.st_dev, st.st_ino)
        count = _U64.unpack_from(self._mm, 32)[0]
        self.next = count - slots if count > slots else 0
        self.state = "ok"
        self._seen = True
        return True

    def _remap(self):
        seen = self._seen
        if not self._map():
            return False
        if seen:
            self.restarts += 1
            self.next = 0
        return True

    def poll(self, limit=None):
        """New complete records (oldest first), at most `limit`."""
        try:
            st = os.stat(self.path)
            ident = (st.st_dev, st.st_ino)
        except OSError:
            ident = None
        if ident is not None and (self._mm is None or ident != self._id):
            self._remap()  # a new file at the path (renamed restart), or the ring appeared
        if self._mm is None:
            return []
        if _U64.unpack_from(self._mm, 0)[0] != MAGIC:
            return []  # being re-initialised in place: wait
        if _U64.unpack_from(self._mm, 24)[0] != self._gen:
            if not self._remap():  # re-initialised in place: new run, maybe another slot count
                return []
        mm = self._mm
        count = _U64.unpack_from(mm, 32)[0]
        if count < self.next:
            self.next = 0
            self.restarts += 1
        if count - self.next > self._slots:
            self.lost += count - self._slots - self.next
            self.next = count - self._slots
        next0, lost0 = self.next, self.lost
        out = []
        while self.next < count and (limit is None or len(out) < limit):
            i = self.next
            self.next += 1
            off = HEADER_SIZE + (i % self._slots) * RECORD_SIZE
            want = 2 * i + 2
            seq, frame, present, gpu, call, done, copy, fields = _SLOT.unpack_from(mm, off)
            # One copy of the slot, then the sequence number again: unchanged = not torn.
            if seq != want or _U64.unpack_from(mm, off)[0] != want:
                self.lost += 1
                continue
            out.append(FeedRecord(frame=frame, present_ns=present, gpu=gpu,
                                  present_call_ns=call if fields & F_PRESENT_CALL else None,
                                  gpu_done_ns=done if fields & F_GPU_DONE else None,
                                  copy_ns=copy if fields & F_COPY else None))
        # Restarted in place during the batch: the records may mix two runs. Drop them; the next poll follows.
        if _U64.unpack_from(mm, 0)[0] != MAGIC or _U64.unpack_from(mm, 24)[0] != self._gen:
            self.next, self.lost = next0, lost0
            return []
        return out

    def close(self):
        self._unmap()


class CsvTail:
    """The frame CSV (frame,present_ns,gpu[,...]) read from where it stopped; columns by name."""

    def __init__(self, path, chunk=4 << 20):
        self.path, self.chunk = path, chunk
        self.pos, self.cols, self.partial = 0, None, ""
        self.bad = 0

    def poll(self, limit=None):
        try:
            with open(self.path, "rb") as f:
                f.seek(self.pos)
                data = f.read(self.chunk)
                self.pos = f.tell()
        except OSError:
            return []
        if not data:
            return []
        lines = (self.partial + data.decode("utf-8", errors="replace")).split("\n")
        self.partial = lines.pop()
        if len(self.partial) > self.chunk:  # no newline for a whole chunk: not a frame CSV line
            self.partial = ""
            self.bad += 1
        out = []
        for line in lines:
            line = line.strip()
            if not line:
                continue
            parts = [p.strip() for p in line.split(",")]
            if self.cols is None:
                if "frame" in parts and "present_ns" in parts:
                    self.cols = {c: i for i, c in enumerate(parts)}
                else:
                    self.bad += 1
                continue

            def val(name):
                i = self.cols.get(name)
                if i is None or i >= len(parts) or parts[i] == "":
                    return None
                return int(parts[i])

            try:
                frame, present = val("frame"), val("present_ns")
                if frame is None or present is None:
                    raise ValueError
                gpu = val("gpu")
                out.append(FeedRecord(frame=frame, present_ns=present, gpu=-1 if gpu is None else gpu,
                                      present_call_ns=val("present_call_ns"), gpu_done_ns=val("gpu_done_ns"),
                                      copy_ns=val("copy_ns")))
            except ValueError:
                self.bad += 1
        return out[:limit] if limit is not None else out


class FrameFeed:
    """The ring when there is a valid one at `ring_path`, else the CSV at `csv_path`.

    Once the ring is valid it is used from then on (records newer than the last CSV frame only, so
    switching over repeats nothing)."""

    def __init__(self, ring_path=None, csv_path=None):
        self.ring = RingReader(ring_path) if ring_path else None
        self.csv = CsvTail(csv_path) if csv_path else None
        self.source = "none"
        self._last_csv_frame = None

    def poll(self, limit=None):
        if self.ring is not None:
            if self.ring.state != "ok":
                self.ring.poll(0)  # picks the file up once it appears
            if self.ring.state == "ok":
                switching = self.source == "csv"
                self.source = "ring"
                recs = self.ring.poll(limit)
                if switching and self._last_csv_frame is not None:
                    recs = [r for r in recs if r.frame > self._last_csv_frame]
                return recs
        if self.csv is not None:
            self.source = "csv"
            recs = self.csv.poll(limit)
            if recs:
                self._last_csv_frame = recs[-1].frame
            return recs
        self.source = "none"
        return []

    @property
    def lost(self):
        return self.ring.lost if self.ring is not None else 0
