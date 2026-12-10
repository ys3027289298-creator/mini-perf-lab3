/*
 * p3_escape_html 的 CPython 扩展（高性能产品路径）。
 *
 * 为什么在 ctypes 之外再加扩展：验收口径是 2400 字符一次 <= 1 µs，
 * 而 ctypes 一次调用的固定封送开销约 0.3–0.6 µs，还要再做一次
 * bytes->str 解码；扩展直接经 CPython C API 取输入的 UTF-8 指针
 * （纯 ASCII 紧凑串就是对象内部缓冲，零拷贝），内核单遍扫描发射，
 * 再用 PyUnicode_DecodeUTF8 一次构造结果 str。
 *
 * 内存口径（“额外开销不超过输出的两成”）：
 *   - C 内核本身零堆分配（见 tests/test_escape_alloc.c 的链接期拦截）；
 *   - str 路径只用一块 6n+1 的最坏上界临时缓冲（四个实体最长 6 字节/
 *     输入字节），写入长度恰为转义结果 on，随后 free；驻留页只有 on；
 *   - bytes 路径先算确切长度，直接写进返回的 PyBytes 内部缓冲，
 *     除输出对象外没有任何临时块。
 *
 * 语义与 src/escape_html.c 的 p3_escape_html_n 完全一致；
 * tests/test_escape_py.py 会把扩展与 ctypes 回退路径逐串对账。
 */
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"

/* 取 str/bytes 的 UTF-8（或原始字节）指针与长度；失败时已设置异常。 */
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
    PyErr_SetString(PyExc_TypeError, "escape_html 只接受 str 或 bytes");
    return NULL;
}

/* str -> str：无特殊字符时原样返回同一个对象（零拷贝、零分配）。 */
static PyObject *
escape_html_str(PyObject *self, PyObject *arg)
{
    (void)self;
    Py_ssize_t n_in = 0;
    const char *u8 = as_utf8(arg, &n_in);
    if (u8 == NULL)
        return NULL;
    size_t n = (size_t)n_in;

    /* 最坏展开上界：每个输入字节最多换成 6 字节实体（&quot;）。 */
    size_t cap = n * 6 + 1;
    char *tmp = (char *)malloc(cap);
    if (tmp == NULL)
        return PyErr_NoMemory();

    size_t out_n = p3_escape_html_n(u8, n, tmp, cap);
    if (out_n == n) {
        /* 输出与输入等长 ⇒ 没有任何特殊字符（任一实体都严格变长）。
           临时缓冲丢弃，把原对象原样返回。 */
        free(tmp);
        Py_INCREF(arg);
        return arg;
    }

    PyObject *out = PyUnicode_DecodeUTF8(tmp, (Py_ssize_t)out_n, "strict");
    free(tmp);
    return out; /* 可能为 NULL（解码失败，理论上不会：输出是合法 UTF-8） */
}

/* str/bytes -> bytes：结果直接写入新 PyBytes 的内部缓冲，无中间拷贝；
   bytes 输入且无特殊字符时原样返回同一个 bytes 对象。 */
static PyObject *
escape_html_bytes(PyObject *self, PyObject *arg)
{
    (void)self;
    Py_ssize_t n_in = 0;
    const char *u8 = as_utf8(arg, &n_in);
    if (u8 == NULL)
        return NULL;
    size_t n = (size_t)n_in;

    size_t need = p3_escape_html_len_n(u8, n);
    if (need == n && PyBytes_Check(arg)) {
        Py_INCREF(arg);
        return arg; /* 无特殊字符的 bytes 原样返回 */
    }

    PyObject *outb = PyBytes_FromStringAndSize(NULL, (Py_ssize_t)need);
    if (outb == NULL)
        return NULL;
    char *ob = PyBytes_AsString(outb);
    p3_escape_html_n(u8, n, ob, need + 1);
    return outb;
}

static PyMethodDef p3escape_methods[] = {
    {"escape_html_str", (PyCFunction)escape_html_str, METH_O,
     "Escape & < > \" to HTML entities; str in, str out; identity if none."},
    {"escape_html_bytes", (PyCFunction)escape_html_bytes, METH_O,
     "Escape UTF-8/bytes to HTML entities; bytes out, exact-size output."},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef p3escape_module = {
    PyModuleDef_HEAD_INIT,
    "_p3escape",
    "Fast HTML escaping core (SSE2) for mini-perf-lab3.",
    -1,
    p3escape_methods,
    NULL, NULL, NULL, NULL
};

PyMODINIT_FUNC
PyInit__p3escape(void)
{
    return PyModule_Create(&p3escape_module);
}
