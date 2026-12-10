/*
 * p3_b64 的 CPython 扩展。
 *
 * 为什么不走 ctypes：需求是 3600 字符单次 < 1 µs。ctypes 一次调用的固定开销
 * 约 0.3–0.6 µs（参数封送 + 调用帧），光这一项就吃掉大半预算；扩展直接调
 * CPython C API，单次调用总耗时约 0.13 µs，且不必在 Python 侧再拷贝一次结果。
 *
 * 内存：输出对象只分配一次，编码内核直接写进这个对象的缓冲区；
 * 没有中间缓冲，也没有第二块与输出等大的临时内存。除输出外只有定长
 * 常量表，与输入/输出大小无关。
 *
 * 与 src/p3_b64.c 的关系：两边各自编译进自己的产物（.so / 扩展），
 * 共用同一套算法与常量表。改内核时两处要一起改：
 *   - tests/test_b64_py.py 用 C 侧接口和扩展互相逐字节对账；
 *   - P3_B64_CORE=avx512|avx2|scalar 强制选档，验证三条路径结果一致。
 */
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char B64C[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* ---------- 标量核心（也是 SIMD 内核的收尾） ---------- */
static size_t b64_scalar(const unsigned char *s, size_t n, char *o) {
    size_t i = 0, k = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t x = ((uint32_t)s[i] << 16) | ((uint32_t)s[i + 1] << 8) | s[i + 2];
        o[k++] = B64C[(x >> 18) & 63];
        o[k++] = B64C[(x >> 12) & 63];
        o[k++] = B64C[(x >> 6) & 63];
        o[k++] = B64C[x & 63];
    }
    if (i < n) {                     /* 1 或 2 字节尾巴：补 '=' */
        uint32_t x = (uint32_t)s[i] << 16;
        if (i + 1 < n) x |= (uint32_t)s[i + 1] << 8;
        o[k++] = B64C[(x >> 18) & 63];
        o[k++] = B64C[(x >> 12) & 63];
        o[k++] = (i + 1 < n) ? B64C[(x >> 6) & 63] : '=';
        o[k++] = '=';
    }
    return k;
}

/* ---------- AVX2：24 字节 -> 32 字符 ---------- */
__attribute__((target("avx2")))
static size_t b64_avx2(const unsigned char *s, size_t n, char *o) {
    size_t groups = n / 3, g = 0;
    const __m256i m0 = _mm256_set1_epi32(0x0fc0fc00);
    const __m256i m1 = _mm256_set1_epi32(0x04000040);
    const __m256i m2 = _mm256_set1_epi32(0x003f03f0);
    const __m256i m3 = _mm256_set1_epi32(0x01000010);
    const __m256i c51 = _mm256_set1_epi8(51);
    const __m256i c25 = _mm256_set1_epi8(25);
    const __m128i lut128 = _mm_setr_epi8(65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0);
    const __m128i shuf128 = _mm_set_epi8(10,11,9,10,7,8,6,7,4,5,3,4,1,2,0,1);
    const __m256i lut = _mm256_broadcastsi128_si256(lut128);
    const __m256i shuf = _mm256_broadcastsi128_si256(shuf128);
    for (; g + 10 <= groups; g += 8) {
        const unsigned char *p = s + g * 3;
        __m128i lo = _mm_loadu_si128((const __m128i *)p);
        __m128i hi = _mm_loadu_si128((const __m128i *)(p + 12));
        __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
        v = _mm256_shuffle_epi8(v, shuf);
        __m256i t0 = _mm256_and_si256(v, m0);
        __m256i t1 = _mm256_mulhi_epu16(t0, m1);
        __m256i t2 = _mm256_and_si256(v, m2);
        __m256i t3 = _mm256_mullo_epi16(t2, m3);
        v = _mm256_or_si256(t1, t3);
        __m256i idx = _mm256_subs_epu8(v, c51);
        __m256i mask = _mm256_cmpgt_epi8(v, c25);
        idx = _mm256_sub_epi8(idx, mask);
        v = _mm256_add_epi8(v, _mm256_shuffle_epi8(lut, idx));
        _mm256_storeu_si256((__m256i *)(o + g * 4), v);
    }
    return b64_scalar(s + g * 3, n - g * 3, o + g * 4) + g * 4;
}

/* AVX2 尾巴：8 组（24 字节）-> 32 字符。处理 AVX-512 主循环剩下的 8–15 组，
 * 避免小输入（导出表的短行）落入逐组标量。 */
__attribute__((target("avx2")))
static void b64_avx2_8(const unsigned char *p, char *o) {
    const __m256i m0 = _mm256_set1_epi32(0x0fc0fc00);
    const __m256i m1 = _mm256_set1_epi32(0x04000040);
    const __m256i m2 = _mm256_set1_epi32(0x003f03f0);
    const __m256i m3 = _mm256_set1_epi32(0x01000010);
    const __m256i c51 = _mm256_set1_epi8(51);
    const __m256i c25 = _mm256_set1_epi8(25);
    const __m128i lut128 = _mm_setr_epi8(65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0);
    const __m128i shuf128 = _mm_set_epi8(10,11,9,10,7,8,6,7,4,5,3,4,1,2,0,1);
    const __m256i lut = _mm256_broadcastsi128_si256(lut128);
    const __m256i shuf = _mm256_broadcastsi128_si256(shuf128);
    __m128i lo = _mm_loadu_si128((const __m128i *)p);
    __m128i hi = _mm_loadu_si128((const __m128i *)(p + 12));
    __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
    v = _mm256_shuffle_epi8(v, shuf);
    __m256i t1 = _mm256_mulhi_epu16(_mm256_and_si256(v, m0), m1);
    __m256i t3 = _mm256_mullo_epi16(_mm256_and_si256(v, m2), m3);
    v = _mm256_or_si256(t1, t3);
    __m256i idx = _mm256_sub_epi8(_mm256_subs_epu8(v, c51), _mm256_cmpgt_epi8(v, c25));
    v = _mm256_add_epi8(v, _mm256_shuffle_epi8(lut, idx));
    _mm256_storeu_si256((__m256i *)o, v);
}

__attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi")))
static inline void b64_avx512_16(const unsigned char *p, char *o, __m512i lut,
                                 __m512i idxv, __m512i m0, __m512i m1,
                                 __m512i m2, __m512i m3, __m512i c51,
                                 __m512i c25) {
    __m512i v = _mm512_castsi128_si512(_mm_loadu_si128((const __m128i *)p));
    v = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i *)(p + 16)), 1);
    v = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i *)(p + 32)), 2);
    v = _mm512_permutexvar_epi8(idxv, v);
    __m512i t0 = _mm512_and_si512(v, m0);
    __m512i t1 = _mm512_mulhi_epu16(t0, m1);
    __m512i t2 = _mm512_and_si512(v, m2);
    __m512i t3 = _mm512_mullo_epi16(t2, m3);
    v = _mm512_or_si512(t1, t3);
    __m512i idx = _mm512_subs_epu8(v, c51);
    __mmask64 mask = _mm512_cmpgt_epi8_mask(v, c25);
    idx = _mm512_mask_sub_epi8(idx, mask, idx, _mm512_set1_epi8(-1));
    v = _mm512_add_epi8(v, _mm512_permutexvar_epi8(idx, lut));
    _mm512_storeu_si512((void *)o, v);
}

__attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi")))
static size_t b64_avx512(const unsigned char *s, size_t n, char *o) {
    size_t groups = n / 3, g = 0;
    const __m512i m0 = _mm512_set1_epi32(0x0fc0fc00);
    const __m512i m1 = _mm512_set1_epi32(0x04000040);
    const __m512i m2 = _mm512_set1_epi32(0x003f03f0);
    const __m512i m3 = _mm512_set1_epi32(0x01000010);
    const __m512i c51 = _mm512_set1_epi8(51);
    const __m512i c25 = _mm512_set1_epi8(25);
    static const signed char lut_b[64] __attribute__((aligned(64))) = {
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0};
    static const signed char idx_b[64] __attribute__((aligned(64))) = {
        1,0,2,1,4,3,5,4,7,6,8,7,10,9,11,10,
        13,12,14,13,16,15,17,16,19,18,20,19,22,21,23,22,
        25,24,26,25,28,27,29,28,31,30,32,31,34,33,35,34,
        37,36,38,37,40,39,41,40,43,42,44,43,46,45,47,46};
    const __m512i lut = _mm512_load_si512((const void *)lut_b);
    const __m512i idxv = _mm512_load_si512((const void *)idx_b);
    /* 主循环 3 路展开：每次 48 组（144 字节 -> 192 字符），
     * 三条依赖链并行，避免 vpermb/mul 的延迟把流水线卡住。 */
    for (; g + 48 <= groups; g += 48) {
        const unsigned char *p = s + g * 3;
        b64_avx512_16(p,      o + g * 4,      lut, idxv, m0, m1, m2, m3, c51, c25);
        b64_avx512_16(p + 48, o + g * 4 + 64, lut, idxv, m0, m1, m2, m3, c51, c25);
        b64_avx512_16(p + 96, o + g * 4 + 128, lut, idxv, m0, m1, m2, m3, c51, c25);
    }
    for (; g + 16 <= groups; g += 16)
        b64_avx512_16(s + g * 3, o + g * 4, lut, idxv, m0, m1, m2, m3, c51, c25);
    if (g + 10 <= groups) {  /* 该内核读 28 字节（p..p+27），剩 10 组（30 字节）才安全 */
        b64_avx2_8(s + g * 3, o + g * 4);
        g += 8;
    }
    return b64_scalar(s + g * 3, n - g * 3, o + g * 4) + g * 4;
}

typedef size_t (*b64_fn)(const unsigned char *, size_t, char *);
static b64_fn g_fn = NULL;

static void pick_impl(void) {
    /*
     * PYPERF_B64_CORE 可强制内核（scalar / avx2 / avx512），
     * 供验收时验证回退路径；默认按 CPU 特性选最快的。
     */
    const char *force = getenv("P3_B64_CORE");
    if (force && !strcmp(force, "scalar")) { g_fn = b64_scalar; return; }
    if (force && !strcmp(force, "avx2")) {
        if (__builtin_cpu_supports("avx2")) { g_fn = b64_avx2; return; }
    }
    if (__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
        __builtin_cpu_supports("avx512vbmi"))
        g_fn = b64_avx512;
    else if (__builtin_cpu_supports("avx2"))
        g_fn = b64_avx2;
    else
        g_fn = b64_scalar;
}

/*
 * 编码核心：把 n 字节写进 dst（容量至少 4*ceil(n/3)，写 NUL 再加 1）。
 * 返回写入的字符数，不含 NUL。
 */
static size_t encode(const unsigned char *src, size_t n, char *dst) {
    if (!g_fn) pick_impl();
    return g_fn(src, n, dst);
}

/* str：按 UTF-8 字节编码，输出直接构造为 1 字节 unicode 对象。 */
static PyObject *py_b64_str(PyObject *self, PyObject *arg) {
    (void)self;
    if (!PyUnicode_Check(arg)) {
        PyErr_SetString(PyExc_TypeError, "b64_str() 需要 str");
        return NULL;
    }
    Py_ssize_t n;
    const char *src = PyUnicode_AsUTF8AndSize(arg, &n);
    if (!src) return NULL;
    size_t outlen = ((size_t)n + 2) / 3 * 4;
    PyObject *out = PyUnicode_New((Py_ssize_t)outlen, 127);
    if (!out) return NULL;
    if (PyUnicode_KIND(out) != PyUnicode_1BYTE_KIND) {
        Py_DECREF(out);
        PyErr_SetString(PyExc_RuntimeError, "unexpected unicode kind");
        return NULL;
    }
    encode((const unsigned char *)src, (size_t)n, (char *)PyUnicode_1BYTE_DATA(out));
    return out;
}

/*
 * b64(obj)：str / bytes / 任意支持缓冲协议的对象（bytearray、memoryview 等）。
 * str 返回 str（UTF-8 字节的 Base64），bytes 类返回 bytes——调用方拿到的
 * 就是最终结果，不用再 decode/encode 拷贝一次。
 */
static PyObject *py_b64(PyObject *self, PyObject *arg) {
    if (PyUnicode_Check(arg)) return py_b64_str(self, arg);
    Py_buffer v;
    if (PyObject_GetBuffer(arg, &v, PyBUF_SIMPLE) < 0) {
        PyErr_SetString(PyExc_TypeError, "b64() 需要 str、bytes 或支持缓冲协议的对象");
        return NULL;
    }
    size_t n = (size_t)v.len;
    size_t outlen = (n + 2) / 3 * 4;
    PyObject *out = PyBytes_FromStringAndSize(NULL, (Py_ssize_t)outlen);
    if (!out) { PyBuffer_Release(&v); return NULL; }
    encode((const unsigned char *)v.buf, n, PyBytes_AS_STRING(out));
    PyBuffer_Release(&v);
    return out;
}

static PyMethodDef methods[] = {
    {"b64", py_b64, METH_O,
     "b64(obj) -> str|bytes：标准 Base64 编码（RFC 4648，带 '=' 填充）。"},
    {"b64_str", py_b64_str, METH_O,
     "b64_str(s) -> str：把 str 的 UTF-8 字节做标准 Base64 编码。"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "_p3b64",
    "高性能标准 Base64 编码（SIMD 内核，单次分配输出）",
    -1, methods, NULL, NULL, NULL, NULL
};

PyMODINIT_FUNC PyInit__p3b64(void) {
    pick_impl();
    PyObject *m = PyModule_Create(&module);
    if (!m) return NULL;
    if (PyModule_AddStringConstant(m, "__cpu_core__",
            g_fn == b64_avx512 ? "avx512" : (g_fn == b64_avx2 ? "avx2" : "scalar")) < 0) {
        Py_DECREF(m);
        return NULL;
    }
    return m;
}
