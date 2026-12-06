"""headless 로비용 선택적 native 이동 decoder. 모든 frame 검증·최신 상태·본인 경로 집계 유지."""
import ctypes as c
from collections.abc import MutableMapping
from protocol import ROOT, CONSTANTS, TYPES

DLL_PATH = ROOT / 'artifacts/bin/Release/ServerLabDecoder/ServerLabDecoder.dll'

class Entry(c.Structure):
    _pack_ = 1
    _fields_ = [('sequence', c.c_uint64), ('body', c.c_ubyte * 25), ('valid', c.c_uint8)]

class Result(c.Structure):
    _pack_ = 1
    _fields_ = [(name, c.c_uint32) for name in ('count', 'own_count', 'new_count', 'error')] + [('distance', c.c_double)] + [(name, c.c_float) for name in ('x', 'y', 'z', 'measure_x', 'measure_z')] + [('direction', c.c_int32), ('own_seen', c.c_uint8), ('new_ids', c.c_int32 * 32)]

_library = None

def library():
    global _library
    if _library is None:
        if TYPES['SC_MOVE_PLAYER_PACKET']['size'] != 27 or c.sizeof(Entry) != 34 or c.sizeof(Result) != 177:
            raise RuntimeError('native movement decoder ABI mismatch')
        decoder = c.CDLL(str(DLL_PATH))
        decoder.DecoderLayout.argtypes = []
        decoder.DecoderLayout.restype = c.c_uint64
        if decoder.DecoderLayout() != (c.sizeof(Entry) << 32) | c.sizeof(Result):
            raise RuntimeError('ServerLabDecoder ABI mismatch: run Build-ServerLabDecoder.ps1')
        decoder.DecodeMoves.argtypes = [c.POINTER(Entry), c.c_void_p, c.c_uint32, c.c_uint8, c.c_uint64, c.c_int32, c.c_bool, c.c_bool, c.c_double, c.c_double, c.POINTER(Result)]
        decoder.DecodeMoves.restype = None
        _library = decoder
    return _library

class NativeMoves(MutableMapping):
    def __init__(self):
        self.entries = (Entry * 4096)()
        self.keys_seen = {}
        self.extra = {}
        self.decoder = library().DecodeMoves

    def __len__(self):
        return len(self.keys_seen)

    def __iter__(self):
        return iter(self.keys_seen)

    def __getitem__(self, key):
        if key not in self.keys_seen:
            raise KeyError(key)
        if not 0 <= key < 4096:
            return self.extra[key]
        entry = self.entries[key]
        return entry.sequence, bytes(entry.body)

    def __setitem__(self, key, value):
        self.keys_seen[key] = None
        if not 0 <= key < 4096:
            self.extra[key] = value
            return
        seq, body = value
        if len(body) != 25:
            raise ValueError('invalid move length')
        entry = self.entries[key]
        entry.sequence, entry.valid = seq, 1
        entry.body[:] = body

    def __delitem__(self, key):
        del self.keys_seen[key]
        if 0 <= key < 4096:
            self.entries[key].valid = 0
        else:
            del self.extra[key]

    def feed(self, pending, offset, sequence, own_id, measure, position):
        result = Result()
        buffer = (c.c_ubyte * len(pending)).from_buffer(pending)
        self.decoder(self.entries, c.byref(buffer, offset), len(pending) - offset, CONSTANTS['SC_MOVE_PLAYER'], sequence, own_id if own_id is not None else -1,
                     measure, position is not None, position[0] if position else 0, position[1] if position else 0, c.byref(result))
        for index in range(result.new_count):
            self.keys_seen[result.new_ids[index]] = None
        if len(self.keys_seen) > 4096:
            raise RuntimeError('플레이어 관측 한도 초과')
        if result.error:
            raise ValueError('유효하지 않은 서버 위치')
        return result
