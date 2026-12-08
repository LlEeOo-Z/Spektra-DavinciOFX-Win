"""Windows Vulkan experimental engine C ABI. Arrays cross the boundary in linear RGB32F."""
import ctypes as C
import json
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLOAT = C.POINTER(C.c_float)


class Image(C.Structure):
    _fields_ = [('data', FLOAT), ('width', C.c_uint32), ('height', C.c_uint32),
                ('channels', C.c_uint32)]


class Result(C.Structure):
    _fields_ = [('rgb', FLOAT), ('owner', C.c_void_p), ('width', C.c_uint32),
                ('height', C.c_uint32), ('stride', C.c_uint32), ('ms', C.c_double),
                ('reprint', C.c_int32), ('cached', C.c_int32), ('id', C.c_char * 40)]


BASE = dict(film_stock='kodak_portra_400', print_stock='kodak_portra_endura',
            input_color_space='ITU-R BT.2020', output_color_space='ITU-R BT.2020',
            input_cctf_decoding=False, output_cctf_encoding=False, auto_exposure=False,
            filter_shift_scale=40., print_exposure=1.0, preflash_exposure=0., halation_active=False,
            grain_active=False, grain_sublayers_active=False, glare_active=False,
            contrast_mask_active=False, extended_dynamic_range=False, dir_couplers_active=True)


class Engine:
    def __init__(self, binary=None):
        self.lib = lib = C.CDLL(str(binary or HERE/'build/engine/Release/spektrafilm_engine.dll'))
        ptr, string = C.c_void_p, C.c_char_p
        for name, ret, args in [
            ('spk_engine_create', ptr, [string, ptr]), ('spk_engine_destroy', None, [ptr]),
            ('spk_last_error', string, [ptr]), ('spk_session_release', None, [ptr]),
            ('spk_open', ptr, [ptr, C.POINTER(Image), string, ptr]),
            ('spk_render_float', C.c_int, [ptr, string, C.POINTER(Result)]),
            ('spk_float_result_free', None, [C.POINTER(Result)])]:
            fn = getattr(lib, name)
            fn.argtypes, fn.restype = args, ret
        self.handle = lib.spk_engine_create(str(HERE/'build/engine/resources').encode(), None)
        if not self.handle:
            raise RuntimeError(lib.spk_last_error(None))

    def close(self):
        self.lib.spk_engine_destroy(self.handle)

    def render(self, rgb, controls, width=None):
        x = np.ascontiguousarray(rgb, dtype=np.float32).reshape(-1, 3)
        width = width or 64
        if len(x) % width:
            raise ValueError("Row width must divide pixel count")
        im = Image(x.ctypes.data_as(FLOAT), width, len(x)//width, 3)
        ev, y, m = map(float, controls)
        params = dict(BASE, exposure_compensation_ev=ev, y_filter_shift=y, m_filter_shift=m)
        session = self.lib.spk_open(self.handle, C.byref(im), json.dumps(params).encode(), None)
        if not session:
            raise RuntimeError(self.lib.spk_last_error(self.handle))
        res = Result()
        try:
            if self.lib.spk_render_float(session, b'full', C.byref(res)):
                raise RuntimeError(self.lib.spk_last_error(self.handle))
            assert (res.width, res.height, res.stride) == (width, im.height, width)
            return np.ctypeslib.as_array(res.rgb, shape=(len(x)*3,)).reshape(-1, 3).copy()
        finally:
            self.lib.spk_float_result_free(C.byref(res))
            self.lib.spk_session_release(session)

