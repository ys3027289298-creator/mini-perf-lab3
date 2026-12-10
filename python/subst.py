# -*- coding: utf-8 -*-
"""字符置换快路径的 ctypes 绑定（对应 include/subst.h、src/subst.c）。

用法要点：
- 日志按二进制字节读入（open(path, "rb").read()），置换是逐字节的：
  只改 A-Z/a-z，其余字节原样，因此对 ASCII/UTF-8 日志都安全。
- 入库/导出各换一次：ROT13 是自逆映射，调两次即还原。
- 热路径用 transform_inplace(bytearray)：C 内核零分配、就地改写，
  配合可复用的 bytearray 缓冲，单次调用没有大块内存拷贝。
"""
import ctypes
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
_LIB = None
for cand in (os.path.join(_ROOT, "build", "plain", "libperf3.so"),
              os.path.join(_ROOT, "build", "asan", "libperf3.so")):
    if os.path.exists(cand):
        _LIB = ctypes.CDLL(cand)
        break
if _LIB is None:
    raise RuntimeError("找不到 libperf3.so，先跑 make")

_U8P = ctypes.POINTER(ctypes.c_uint8)

_LIB.p3_subst_level.argtypes = []
_LIB.p3_subst_level.restype = ctypes.c_int
_LIB.p3_subst_level_name.argtypes = []
_LIB.p3_subst_level_name.restype = ctypes.c_char_p
_LIB.p3_subst_vbmi.argtypes = []
_LIB.p3_subst_vbmi.restype = ctypes.c_int

_LIB.p3_subst_rot13_table.argtypes = [_U8P]
_LIB.p3_subst_rot13_alphabet.argtypes = [_U8P, _U8P]
_LIB.p3_subst_rot13_alphabet.restype = None

# 数据指针统一用 c_void_p：可直接传 bytes（只读）与地址整数；
# 表参数用 uint8 指针数组。
_LIB.p3_subst_letters.argtypes = [
    ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, _U8P, _U8P]
_LIB.p3_subst_letters.restype = None
_LIB.p3_subst_apply.argtypes = [
    ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, _U8P]
_LIB.p3_subst_apply.restype = None

# 直接在新建 bytes 对象的内部缓冲里写结果，省掉 ctypes 输出数组 + 再拷贝一次。
# PyBytes_FromStringAndSize(NULL, n) 返回一块未初始化的 n 字节 bytes（结尾 NUL
# 由解释器补上），我们的内核恰好写满 [0,n)，随后原样返回，期间对象只有本线程持有。
_pyapi = ctypes.pythonapi
_pyapi.PyBytes_FromStringAndSize.argtypes = [ctypes.c_void_p, ctypes.c_ssize_t]
_pyapi.PyBytes_FromStringAndSize.restype = ctypes.py_object
_pyapi.PyBytes_AsString.argtypes = [ctypes.py_object]
_pyapi.PyBytes_AsString.restype = ctypes.c_void_p


def _new_bytes_output(n):
    return _pyapi.PyBytes_FromStringAndSize(None, n)


def _rot13_alphabet_bytes():
    up = bytes(ord('A') + (i + 13) % 26 for i in range(26))
    lo = bytes(ord('a') + (i + 13) % 26 for i in range(26))
    return up, lo


_ROT13_UP_B, _ROT13_LO_B = _rot13_alphabet_bytes()
ROT13_UPPER = (ctypes.c_uint8 * 26).from_buffer_copy(_ROT13_UP_B)
ROT13_LOWER = (ctypes.c_uint8 * 26).from_buffer_copy(_ROT13_LO_B)

_ROT13_TABLE_B = bytes(
    (_ROT13_LO_B[i - ord('a')] if ord('a') <= i <= ord('z')
     else _ROT13_UP_B[i - ord('A')] if ord('A') <= i <= ord('Z')
     else i)
    for i in range(256))
ROT13_TABLE = (ctypes.c_uint8 * 256).from_buffer_copy(_ROT13_TABLE_B)


def level():
    """当前 C 分派的内核级别名称：'avx512' / 'avx2' / 'scalar'。"""
    return _LIB.p3_subst_level_name().decode("ascii")


def level_code():
    return _LIB.p3_subst_level()


def vbmi_available():
    return bool(_LIB.p3_subst_vbmi())


def make_alphabet(upper, lower):
    """把长度 26 的 bytes/bytearray（分别给出 A-Z、a-z 的像）转成 ctypes 表。"""
    upper = bytes(upper)
    lower = bytes(lower)
    if len(upper) != 26 or len(lower) != 26:
        raise ValueError("upper/lower 必须各为 26 字节")
    return ((ctypes.c_uint8 * 26).from_buffer_copy(upper),
            (ctypes.c_uint8 * 26).from_buffer_copy(lower))


def transform_inplace(buf, upper=ROT13_UPPER, lower=ROT13_LOWER):
    """就地置换 bytearray；零堆分配（C 内核不分配，Python 侧仅建一个缓冲视图）。

    同一 buf 连续调用两次（相同映射）即还原。
    """
    n = len(buf)
    if n == 0:
        return
    view = ctypes.c_char.from_buffer(buf)
    p = ctypes.addressof(view)
    _LIB.p3_subst_letters(p, p, n, upper, lower)


def substitute(data, upper=ROT13_UPPER, lower=ROT13_LOWER):
    """对 bytes 做一次字母置换，返回新的 bytes（不修改入参）。

    结果直接写入新 bytes 的内部缓冲，无中间拷贝。
    """
    n = len(data)
    if n == 0:
        return b""
    out = _new_bytes_output(n)
    out_ptr = _pyapi.PyBytes_AsString(out)
    _LIB.p3_subst_letters(data, out_ptr, n, upper, lower)
    return out


def apply_table(data, table=ROT13_TABLE):
    """通用 256 字节表置换，返回新 bytes；table 为 256 字节 ctypes 数组/bytes。"""
    n = len(data)
    if n == 0:
        return b""
    if isinstance(table, (bytes, bytearray)):
        table = (ctypes.c_uint8 * 256).from_buffer_copy(bytes(table))
    out = _new_bytes_output(n)
    out_ptr = _pyapi.PyBytes_AsString(out)
    _LIB.p3_subst_apply(data, out_ptr, n, table)
    return out


def rot13(data):
    """ROT13 便捷入口：换一次，再调一次还原。"""
    return substitute(data, ROT13_UPPER, ROT13_LOWER)
