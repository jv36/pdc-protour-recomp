"""LZX decoder used by PDC Pro Tour's XCTD asset compression.

Port of the relevant parts of libmspack's lzxd.c (MSB bit order, regular LZX, reset
interval 0), trimmed to what the Xbox 360 XMemCompress/XCTD streams need. The
bitstream is read MSB-first from 16-bit little-endian words, exactly like libmspack.
"""

from __future__ import annotations

LZX_MIN_MATCH = 2
LZX_MAX_MATCH = 257
LZX_NUM_CHARS = 256
LZX_BLOCKTYPE_INVALID = 0
LZX_BLOCKTYPE_VERBATIM = 1
LZX_BLOCKTYPE_ALIGNED = 2
LZX_BLOCKTYPE_UNCOMPRESSED = 3
LZX_PRETREE_NUM_ELEMENTS = 20
LZX_ALIGNED_NUM_ELEMENTS = 8
LZX_NUM_PRIMARY_LENGTHS = 7
LZX_NUM_SECONDARY_LENGTHS = 249
LZX_PRETREE_MAXSYMBOLS = 20
LZX_PRETREE_TABLEBITS = 6
LZX_MAINTREE_MAXSYMBOLS = 256 + 290 * 8
LZX_MAINTREE_TABLEBITS = 12
LZX_LENGTH_MAXSYMBOLS = 249 + 1
LZX_LENGTH_TABLEBITS = 12
LZX_ALIGNED_MAXSYMBOLS = 8
LZX_ALIGNED_TABLEBITS = 7
LZX_FRAME_SIZE = 32768
LZX_LENTABLE_SAFETY = 64
HUFF_MAXBITS = 16
HUFF_SENTINEL = 0xFFFF

POSITION_SLOTS = (30, 32, 34, 36, 38, 42, 50, 66, 98, 162, 290)
EXTRA_BITS = (
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16,
)
POSITION_BASE = []
_pos = 0
for _i in range(290):
    POSITION_BASE.append(_pos)
    if _i < 36:
        _pos += 1 << EXTRA_BITS[_i]
    else:
        _pos += 1 << 17
POSITION_BASE = tuple(POSITION_BASE)


class LZXError(Exception):
    pass


class BitReader:
    __slots__ = ("data", "pos", "end", "bit_buffer", "bits_left")

    def __init__(self, data: bytes | bytearray | memoryview):
        self.data = data
        self.pos = 0
        self.end = len(data)
        self.bit_buffer = 0
        self.bits_left = 0

    def _read_word(self) -> int:
        pos = self.pos
        data = self.data
        end = self.end
        b0 = data[pos] if pos < end else 0
        b1 = data[pos + 1] if pos + 1 < end else 0
        self.pos = pos + 2
        return (b1 << 8) | b0

    def ensure(self, nbits: int) -> None:
        while self.bits_left < nbits:
            word = self._read_word()
            self.bit_buffer |= word << (32 - 16 - self.bits_left)
            self.bits_left += 16

    def peek(self, nbits: int) -> int:
        return (self.bit_buffer >> (32 - nbits)) & ((1 << nbits) - 1)

    def remove(self, nbits: int) -> None:
        self.bit_buffer = (self.bit_buffer << nbits) & 0xFFFFFFFF
        self.bits_left -= nbits

    def read_bits(self, nbits: int) -> int:
        if nbits <= 0:
            return 0
        self.ensure(nbits)
        value = self.bit_buffer >> (32 - nbits)
        self.bit_buffer = (self.bit_buffer << nbits) & 0xFFFFFFFF
        self.bits_left -= nbits
        return value

    def align_word(self) -> None:
        # Mirror libmspack's end-of-frame alignment: ENSURE_BITS(16), then drop
        # bits_left & 15 bits.
        self.ensure(16)
        rem = self.bits_left & 15
        if rem:
            self.remove(rem)

    def discard_to_word_boundary(self) -> int:
        """For uncompressed blocks: drop buffered bits and return byte position."""
        self.bit_buffer = 0
        self.bits_left = 0
        return self.pos


def make_decode_table(nsyms: int, nbits: int, lengths: list[int]) -> list[int]:
    table_size = (1 << nbits) + nsyms * 2 + 16
    table = [0] * table_size
    pos = 0
    table_mask = 1 << nbits
    bit_mask = table_mask >> 1
    for bit_num in range(1, nbits + 1):
        for sym in range(nsyms):
            if lengths[sym] != bit_num:
                continue
            leaf = pos
            pos += bit_mask
            if pos > table_mask:
                raise LZXError("huffman table overrun")
            for k in range(bit_mask):
                table[leaf + k] = sym
        bit_mask >>= 1
    if pos == table_mask:
        return table
    for sym in range(pos, table_mask):
        table[sym] = HUFF_SENTINEL
    next_symbol = nsyms if (table_mask >> 1) < nsyms else (table_mask >> 1)
    pos <<= 16
    table_mask <<= 16
    bit_mask = 1 << 15
    for bit_num in range(nbits + 1, HUFF_MAXBITS + 1):
        for sym in range(nsyms):
            if lengths[sym] != bit_num:
                continue
            if pos >= table_mask:
                raise LZXError("huffman table overflow")
            leaf = pos >> 16
            for fill in range(bit_num - nbits):
                if table[leaf] == HUFF_SENTINEL:
                    table[next_symbol << 1] = HUFF_SENTINEL
                    table[(next_symbol << 1) + 1] = HUFF_SENTINEL
                    table[leaf] = next_symbol
                    next_symbol += 1
                leaf = table[leaf] << 1
                if (pos >> (15 - fill)) & 1:
                    leaf += 1
            table[leaf] = sym
            pos += bit_mask
            if pos > table_mask:
                raise LZXError("huffman table overflow")
        bit_mask >>= 1
    if pos != table_mask:
        for sym in range(nsyms):
            if lengths[sym] != 0:
                raise LZXError("incomplete huffman table")
    return table


def read_huff_sym(br: BitReader, table: list[int], lengths: list[int],
                  nsyms: int, nbits: int) -> int:
    br.ensure(16)
    sym = table[br.peek(nbits)]
    if sym >= nsyms:
        mask = 1 << (32 - nbits)
        while True:
            mask >>= 1
            if mask == 0:
                raise LZXError("huffman decode error")
            if br.bit_buffer & mask:
                sym = (sym << 1) | 1
            else:
                sym = sym << 1
            sym = table[sym]
            if sym < nsyms:
                break
    sym_len = lengths[sym]
    if sym_len <= 0:
        raise LZXError("zero-length huffman symbol")
    br.remove(sym_len)
    return sym


class LZXDecoder:
    def __init__(self, window_bits: int):
        if window_bits < 15 or window_bits > 21:
            raise LZXError(f"unsupported LZX window bits {window_bits}")
        self.window_bits = window_bits
        self.window_size = 1 << window_bits
        self.num_offsets = POSITION_SLOTS[window_bits - 15] << 3
        self.window = bytearray(self.window_size)
        self.R0 = self.R1 = self.R2 = 1
        self.header_read = False
        self.block_type = LZX_BLOCKTYPE_INVALID
        self.block_length = self.block_remaining = 0
        self.intel_filesize = 0
        self.intel_started = False
        self.frame = 0
        self.frame_posn = 0
        self.window_posn = 0
        self.pretree_len = [0] * (LZX_PRETREE_MAXSYMBOLS + LZX_LENTABLE_SAFETY)
        self.pretree_table: list[int] = []
        self.maintree_len = [0] * (LZX_MAINTREE_MAXSYMBOLS + LZX_LENTABLE_SAFETY)
        self.maintree_table: list[int] = []
        self.length_len = [0] * (LZX_LENGTH_MAXSYMBOLS + LZX_LENTABLE_SAFETY)
        self.length_table: list[int] = []
        self.length_empty = False
        self.aligned_len = [0] * (LZX_ALIGNED_MAXSYMBOLS + LZX_LENTABLE_SAFETY)
        self.aligned_table: list[int] = []

    def _read_lengths(self, br: BitReader, lens: list[int], first: int, last: int) -> None:
        pt = self.pretree_len
        for x in range(20):
            pt[x] = br.read_bits(4)
        self.pretree_table = make_decode_table(20, LZX_PRETREE_TABLEBITS, pt)
        table = self.pretree_table
        x = first
        while x < last:
            z = read_huff_sym(br, table, pt, LZX_PRETREE_MAXSYMBOLS, LZX_PRETREE_TABLEBITS)
            if z == 17:
                y = br.read_bits(4) + 4
                end = min(x + y, last)
                while x < end:
                    lens[x] = 0
                    x += 1
            elif z == 18:
                y = br.read_bits(5) + 20
                end = min(x + y, last)
                while x < end:
                    lens[x] = 0
                    x += 1
            elif z == 19:
                y = br.read_bits(1) + 4
                z = read_huff_sym(br, table, pt, LZX_PRETREE_MAXSYMBOLS, LZX_PRETREE_TABLEBITS)
                z = (lens[x] - z) % 17
                end = min(x + y, last)
                while x < end:
                    lens[x] = z
                    x += 1
            else:
                z = (lens[x] - z) % 17
                lens[x] = z
                x += 1

    def decompress(self, data: bytes | bytearray | memoryview, out_length: int) -> bytearray:
        br = BitReader(data)
        window = self.window
        window_size = self.window_size
        window_posn = self.window_posn
        frame_posn = self.frame_posn
        frame = self.frame
        R0, R1, R2 = self.R0, self.R1, self.R2
        out = bytearray(out_length)
        out_pos = 0
        offset = 0
        end_frame = ((offset + out_length) // LZX_FRAME_SIZE) + 1

        while frame < end_frame:
            if not self.header_read:
                intel = br.read_bits(1)
                if intel:
                    i = br.read_bits(16)
                    j = br.read_bits(16)
                else:
                    i = j = 0
                self.intel_filesize = (i << 16) | j
                self.header_read = True

            frame_size = LZX_FRAME_SIZE
            if out_length and (out_length - offset) < frame_size:
                frame_size = out_length - offset
            bytes_todo = frame_posn + frame_size - window_posn

            while bytes_todo > 0:
                if self.block_remaining == 0:
                    if self.block_type == LZX_BLOCKTYPE_UNCOMPRESSED and (self.block_length & 1):
                        # skip odd alignment byte
                        br.pos += 1
                    self.block_type = br.read_bits(3)
                    i = br.read_bits(16)
                    j = br.read_bits(8)
                    self.block_remaining = self.block_length = (i << 8) | j
                    if self.block_type == LZX_BLOCKTYPE_ALIGNED:
                        for k in range(8):
                            self.aligned_len[k] = br.read_bits(3)
                        self.aligned_table = make_decode_table(
                            LZX_ALIGNED_MAXSYMBOLS, LZX_ALIGNED_TABLEBITS, self.aligned_len)
                    if self.block_type in (LZX_BLOCKTYPE_ALIGNED, LZX_BLOCKTYPE_VERBATIM):
                        self._read_lengths(br, self.maintree_len, 0, 256)
                        self._read_lengths(br, self.maintree_len, 256, 256 + self.num_offsets)
                        self.maintree_table = make_decode_table(
                            LZX_MAINTREE_MAXSYMBOLS, LZX_MAINTREE_TABLEBITS, self.maintree_len)
                        if self.maintree_len[0xE8] != 0:
                            self.intel_started = True
                        self._read_lengths(br, self.length_len, 0, LZX_NUM_SECONDARY_LENGTHS)
                        self.length_empty = False
                        try:
                            self.length_table = make_decode_table(
                                LZX_LENGTH_MAXSYMBOLS, LZX_LENGTH_TABLEBITS, self.length_len)
                        except LZXError:
                            if any(self.length_len[k] for k in range(LZX_LENGTH_MAXSYMBOLS)):
                                raise
                            self.length_empty = True
                            self.length_table = [0] * ((1 << LZX_LENGTH_TABLEBITS) +
                                                       LZX_LENGTH_MAXSYMBOLS * 2 + 16)
                    elif self.block_type == LZX_BLOCKTYPE_UNCOMPRESSED:
                        self.intel_started = True
                        # libmspack drops any buffered bits and reads 12 raw bytes
                        # from the current input position (the header is padded to
                        # a 16-bit word boundary, so no extra bytes are consumed).
                        br.bits_left = 0
                        br.bit_buffer = 0
                        if br.pos + 12 > len(br.data):
                            raise LZXError("truncated uncompressed header")
                        R0 = int.from_bytes(br.data[br.pos:br.pos + 4], "little")
                        R1 = int.from_bytes(br.data[br.pos + 4:br.pos + 8], "little")
                        R2 = int.from_bytes(br.data[br.pos + 8:br.pos + 12], "little")
                        br.pos += 12
                        if R0 >= window_size or R1 >= window_size or R2 >= window_size:
                            raise LZXError("bad uncompressed offsets")
                    else:
                        raise LZXError(f"bad block type {self.block_type}")

                this_run = self.block_remaining
                if this_run > bytes_todo:
                    this_run = bytes_todo
                bytes_todo -= this_run
                self.block_remaining -= this_run
                bt = self.block_type
                if bt == LZX_BLOCKTYPE_VERBATIM or bt == LZX_BLOCKTYPE_ALIGNED:
                    main_table = self.maintree_table
                    main_lens = self.maintree_len
                    length_table = self.length_table
                    length_lens = self.length_len
                    aligned_table = self.aligned_table
                    aligned_lens = self.aligned_len
                    num_offsets = self.num_offsets
                    while this_run > 0:
                        main_element = read_huff_sym(
                            br, main_table, main_lens, LZX_MAINTREE_MAXSYMBOLS,
                            LZX_MAINTREE_TABLEBITS)
                        if main_element < LZX_NUM_CHARS:
                            window[window_posn] = main_element
                            window_posn += 1
                            this_run -= 1
                            continue
                        main_element -= LZX_NUM_CHARS
                        match_length = main_element & LZX_NUM_PRIMARY_LENGTHS
                        if match_length == LZX_NUM_PRIMARY_LENGTHS:
                            if self.length_empty:
                                raise LZXError("length symbol needed but tree empty")
                            length_footer = read_huff_sym(
                                br, length_table, length_lens, LZX_LENGTH_MAXSYMBOLS,
                                LZX_LENGTH_TABLEBITS)
                            match_length += length_footer
                        match_length += LZX_MIN_MATCH
                        match_offset = main_element >> 3
                        if match_offset == 0:
                            match_offset = R0
                        elif match_offset == 1:
                            match_offset = R1
                            R1 = R0
                            R0 = match_offset
                        elif match_offset == 2:
                            match_offset = R2
                            R2 = R0
                            R0 = match_offset
                        else:
                            if match_offset >= 36:
                                extra = 17
                            else:
                                extra = EXTRA_BITS[match_offset]
                            match_offset = POSITION_BASE[match_offset] - 2
                            if extra >= 3 and bt == LZX_BLOCKTYPE_ALIGNED:
                                if extra > 3:
                                    verbatim_bits = br.read_bits(extra - 3)
                                    match_offset += verbatim_bits << 3
                                aligned_bits = read_huff_sym(
                                    br, aligned_table, aligned_lens, LZX_ALIGNED_MAXSYMBOLS,
                                    LZX_ALIGNED_TABLEBITS)
                                match_offset += aligned_bits
                            elif extra:
                                verbatim_bits = br.read_bits(extra)
                                match_offset += verbatim_bits
                            R2 = R1
                            R1 = R0
                            R0 = match_offset
                        if window_posn + match_length > window_size:
                            raise LZXError("match ran over window wrap")
                        rundest = window_posn
                        remaining_match = match_length
                        if match_offset > window_posn:
                            # Wrap around the window. Use a byte loop: when the
                            # match is longer than the offset, later source bytes
                            # are the bytes we just produced.
                            runsrc = window_size - (match_offset - window_posn)
                            for _ in range(remaining_match):
                                window[rundest] = window[runsrc]
                                rundest += 1
                                runsrc += 1
                                if runsrc == window_size:
                                    runsrc = 0
                        else:
                            runsrc = rundest - match_offset
                            if match_offset >= remaining_match:
                                window[rundest:rundest + remaining_match] = \
                                    window[runsrc:runsrc + remaining_match]
                            else:
                                for _ in range(remaining_match):
                                    window[rundest] = window[runsrc]
                                    rundest += 1
                                    runsrc += 1
                        this_run -= match_length
                        window_posn += match_length
                elif bt == LZX_BLOCKTYPE_UNCOMPRESSED:
                    n = this_run
                    src_pos = br.pos
                    if src_pos + n > len(br.data):
                        # zero-pad like libmspack input buffer would
                        avail = len(br.data) - src_pos
                        window[window_posn:window_posn + avail] = br.data[src_pos:src_pos + avail]
                        if n > avail:
                            window[window_posn + avail:window_posn + n] = bytes(n - avail)
                        br.pos = len(br.data)
                    else:
                        window[window_posn:window_posn + n] = br.data[src_pos:src_pos + n]
                        br.pos = src_pos + n
                    window_posn += n
                    this_run -= n
                else:
                    raise LZXError("invalid block type in decode")
                if this_run < 0:
                    if -this_run > self.block_remaining:
                        raise LZXError("block overrun")
                    self.block_remaining -= -this_run

            if (window_posn - frame_posn) != frame_size:
                raise LZXError("decoded frame size mismatch")
            # frame output
            if frame_posn + frame_size > window_size:
                # shouldn't happen with frame size <= 32768 and window multiple of it
                raise LZXError("frame wraps window")
            chunk = window[frame_posn:frame_posn + frame_size]
            if (self.intel_started and self.intel_filesize and frame < 32768 and
                    frame_size > 10):
                # E8 preprocessing undo
                buf = bytearray(chunk)
                curpos = offset
                filesize = self.intel_filesize
                dataend = frame_size - 10
                di = 0
                while di < dataend:
                    if buf[di] == 0xE8:
                        abs_off = int.from_bytes(buf[di + 1:di + 5], "little", signed=True)
                        if -curpos <= abs_off < filesize:
                            if abs_off >= 0:
                                rel_off = abs_off - curpos
                            else:
                                rel_off = abs_off + filesize
                            buf[di + 1:di + 5] = (rel_off & 0xFFFFFFFF).to_bytes(4, "little")
                        di += 5
                        curpos += 5
                    else:
                        di += 1
                        curpos += 1
                chunk = buf
            take = min(frame_size, out_length - out_pos)
            out[out_pos:out_pos + take] = chunk[:take]
            out_pos += take
            offset += take
            # realign bitstream at end of frame
            if br.bits_left > 0:
                br.ensure(16)
            rem = br.bits_left & 15
            if rem:
                br.remove(rem)
            frame_posn += frame_size
            frame += 1
            if window_posn == window_size:
                window_posn = 0
            if frame_posn == window_size:
                frame_posn = 0

        self.window_posn = window_posn
        self.frame_posn = frame_posn
        self.frame = frame
        self.R0, self.R1, self.R2 = R0, R1, R2
        if out_pos != out_length:
            raise LZXError(f"output length mismatch {out_pos} != {out_length}")
        return out
