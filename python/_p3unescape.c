/*
 * p3_unescape_html 的 CPython 扩展（产品高性能路径）。
 *
 * 为什么在 ctypes 之外再加扩展：
 *   题面要求 2400 字符还原一次 <= 1 us、100 万字符 <= 300 us，
 *   且峰值内存 <= 输出的 1.2 倍。ctypes 单次调用的固定封送开销约
 *   0.3-0.6 us，包装层还要 encode/decode 并至少各持一块整串缓冲；
 *   扩展直接经 CPython C API 取输入指针、调用同一份 SSE2 内核，
 *   并把结果直接写进返回 str 的内部缓冲（ASCII 快路径），
 *   一次调用只有「输出对象」这一块堆分配。
 *
 * 内存口径（峰值 <= 输出的 1.2 倍）：
 *   - ASCII 输入（性能/验收夹具都是 ASCII 上报串）：先 p3_unescape_html_len_n
 *     求确切输出长度，PyUnicode_New(out_n, 127) 建紧凑 ASCII str，
 *     内核直接把还原结果写进 PyUnicode_1BYTE_DATA，无临时缓冲、
 *     无二次拷贝；调用期唯一堆块就是返回的 str（+ 固定对象头）。
 *   - 含非 ASCII（UTF-8 多字节）：内核字节透传产出合法 UTF-8，
 *     走一块 out_n+1 临时缓冲 + PyUnicode_DecodeUTF8 的正确回退路径。
 *   - bytes 入口：结果直接写进 PyBytes 内部缓冲；bytes 输入且无实体时
 *     原样返回同一对象。
 *   - C 内核本身零堆分配（见 tests/test_unescape_alloc.c 的链接期拦截）。
 *
 * 语义与 src/unescape_html.c 的 p3_unescape_html_n 完全一致；
 * tests/test_unescape_py.py 会把扩展与 ctypes 回退路径逐串对账。
 */
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"

/* 取 str 的 UTF-8 指针/长度，或 bytes 的原始指针/长度；失败已设置异常。 */
static const char *
as_utf8(PyObject *arg, Py_ssize_t *n)
{
    if (PyBytes_Check(arg)) {
        char *p = NULL;
        if (PyBytes_AsStringAndSize(arg, &p, n) < 0)
            return NULL;
        return p;
    }
    if (PyUnicode_Check(arg)) {
        const char *p = PyUnicode_AsUTF8AndSize(arg, n);
        if (p == NULL)
            return NULL;
        return p;
    }
    PyErr_SetString(PyExc_TypeError, "unescape_html 只接受 str 或 bytes");
    return NULL;
}

/* str -> str：五实体还原；没有可识别实体时原样返回同一个对象。 */
static PyObject *
unescape_html_str(PyObject *self, PyObject *arg)
{
    (void)self;
    if (!PyUnicode_Check(arg)) {
        PyErr_SetString(PyExc_TypeError, "unescape_html(str) 只接受 str");
        return NULL;
    }
    Py_ssize_t n_in = 0;
    const char *u8 = PyUnicode_AsUTF8AndSize(arg, &n_in);
    if (u8 == NULL)
        return NULL;
    size_t n = (size_t)n_in;

    size_t out_n = p3_unescape_html_len_n(u8, n);
    if (out_n == n) {
        /* 还原不会变长：长度不变 ⇒ 没有任何被识别的实体。
           零拷贝、零分配，把原对象原样返回。 */
        Py_INCREF(arg);
        return arg;
    }

    if (PyUnicode_IS_ASCII(arg)) {
        /* ASCII 快路径：结果每字符 1 字节，直接写入返回 str 的内部缓冲，
           不经过任何临时 malloc / decode 拷贝。 */
        PyObject *out = PyUnicode_New((Py_ssize_t)out_n, 127);
        if (out == NULL)
            return NULL;
        char *dst = (char *)PyUnicode_1BYTE_DATA(out);
        size_t k = p3_unescape_html_n(u8, n, dst, out_n + 1);
        if (k != out_n) {
            PyErr_Format(PyExc_RuntimeError,
                         "unescape length mismatch: kernel=%zu len=%zu", k, out_n);
            Py_DECREF(out);
            return NULL;
        }
        return out;
    }

    /* 非 ASCII str：输入是 UTF-8 多字节，内核按字节透传，输出仍是合法
       UTF-8；用一块精确大小的临时缓冲承接，再一次解码成 str。 */
    char *tmp = (char *)malloc(out_n + 1);
    if (tmp == NULL)
        return PyErr_NoMemory();
    size_t k = p3_unescape_html_n(u8, n, tmp, out_n + 1);
    PyObject *out = PyUnicode_DecodeUTF8(tmp, (Py_ssize_t)k, "strict");
    free(tmp);
    return out; /* 理论上不会为 NULL：输出是合法 UTF-8 */
}

/* str/bytes -> bytes：还原后的 UTF-8/原始字节，精确大小、无中间拷贝；
   bytes 输入且无实体时原样返回同一个 bytes 对象。 */
static PyObject *
unescape_html_bytes(PyObject *self, PyObject *arg)
{
    (void)self;
    Py_ssize_t n_in = 0;
    const char *u8 = as_utf8(arg, &n_in);
    if (u8 == NULL)
        return NULL;
    size_t n = (size_t)n_in;

    size_t need = p3_unescape_html_len_n(u8, n);
    if (need == n && PyBytes_Check(arg)) {
        Py_INCREF(arg);
        return arg;
    }

    PyObject *outb = PyBytes_FromStringAndSize(NULL, (Py_ssize_t)need);
    if (outb == NULL)
        return NULL;
    char *ob = PyBytes_AsString(outb);
    size_t k = p3_unescape_html_n(u8, n, ob, need + 1);
    if (k != need) {
        PyErr_Format(PyExc_RuntimeError,
                     "unescape_bytes length mismatch: kernel=%zu len=%zu", k, need);
        Py_DECREF(outb);
        return NULL;
    }
    return outb;
}

static PyMethodDef p3unescape_methods[] = {
    {"unescape_html_str", (PyCFunction)unescape_html_str, METH_O,
     "Decode the five HTML entities (&amp; &lt; &gt; &quot; &#39;) back to "
     "their characters; str in, str out; same object if no entity."},
    {"unescape_html_bytes", (PyCFunction)unescape_html_bytes, METH_O,
     "Decode HTML entities to UTF-8/raw bytes; exact-size output."},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef p3unescape_module = {
    PyModuleDef_HEAD_INIT,
    "_p3unescape",
    "Fast HTML-entity unescaping core (SSE2) for mini-perf-lab3.",
    -1,
    p3unescape_methods,
    NULL, NULL, NULL, NULL
};

PyMODINIT_FUNC
PyInit__p3unescape(void)
{
    return PyModule_Create(&p3unescape_module);
}
