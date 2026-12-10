/* CPython 原生绑定：让去空白整次只在 C 里走一遍，Python 侧不再经过
 * ctypes 的参数打包与结果构造。与 perf3.py 的纯 ctypes 路径语义完全相同。
 *
 * 由 Makefile 在装有 Python 开发头文件时编译为 perf3_native.<ext>；
 * perf3.py 优先加载它，找不到就退回 ctypes 实现。 */
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include "perf3.h"

/* 只接受 str；返回去空白后的新 str。
 * 空白定义与 p3_trim_span 一致：空格与 \t\n\v\f\r。
 * 整串只做一次内容复制（构造结果），输入对象不做任何修改。 */
static int ws_cp(Py_UCS4 c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* UTF-8 无法表示（如孤立代理项）时的退路：按码点扫，语义相同。 */
static PyObject *trim_codepoints(PyObject *s) {
    Py_ssize_t n = PyUnicode_GET_LENGTH(s), b = 0, e = n;
    int kind = PyUnicode_KIND(s);
    const void *data = PyUnicode_DATA(s);
    while (b < e && ws_cp(PyUnicode_READ(kind, data, b))) b++;
    while (e > b && ws_cp(PyUnicode_READ(kind, data, e - 1))) e--;
    return PyUnicode_Substring(s, b, e);
}

static PyObject *native_trim(PyObject *self, PyObject *arg) {
    (void)self;
    if (!PyUnicode_Check(arg)) {
        PyErr_SetString(PyExc_TypeError, "trim() expects str");
        return NULL;
    }
    Py_ssize_t n = 0;
    const char *buf = PyUnicode_AsUTF8AndSize(arg, &n);
    if (!buf) {
        if (PyErr_ExceptionMatches(PyExc_UnicodeEncodeError)) {
            PyErr_Clear();
            return trim_codepoints(arg);
        }
        return NULL;
    }
    p3_trim_span_t sp = p3_trim_span_n(buf, (size_t)n);
    return PyUnicode_FromStringAndSize(buf + sp.start,
                                       (Py_ssize_t)(sp.end - sp.start));
}

/* 只返回长度（Python str 的字符数）。纯 ASCII 时字节数即字符数；
 * 含非 ASCII 时按结果串取字符数，与 len(trim(s)) 一致。 */
static PyObject *native_trim_len(PyObject *self, PyObject *arg) {
    (void)self;
    if (!PyUnicode_Check(arg)) {
        PyErr_SetString(PyExc_TypeError, "trim_len() expects str");
        return NULL;
    }
    Py_ssize_t n = 0;
    const char *buf = PyUnicode_AsUTF8AndSize(arg, &n);
    if (!buf) {
        if (PyErr_ExceptionMatches(PyExc_UnicodeEncodeError)) {
            PyErr_Clear();
            PyObject *t = trim_codepoints(arg);
            if (!t) return NULL;
            Py_ssize_t chars = PyUnicode_GET_LENGTH(t);
            Py_DECREF(t);
            return PyLong_FromSsize_t(chars);
        }
        return NULL;
    }
    p3_trim_span_t sp = p3_trim_span_n(buf, (size_t)n);
    Py_ssize_t bytes = (Py_ssize_t)(sp.end - sp.start);
    if (n == (Py_ssize_t)PyUnicode_GET_LENGTH(arg)) {
        return PyLong_FromSsize_t(bytes);
    }
    PyObject *r = PyUnicode_FromStringAndSize(buf + sp.start, bytes);
    if (!r) return NULL;
    Py_ssize_t chars = PyUnicode_GET_LENGTH(r);
    Py_DECREF(r);
    return PyLong_FromSsize_t(chars);
}

static PyMethodDef native_methods[] = {
    {"trim", native_trim, METH_O, "去掉两端空白，返回新 str"},
    {"trim_len", native_trim_len, METH_O, "去掉两端空白后的字符数"},
    {NULL, NULL, 0, NULL},
};

static struct PyModuleDef native_module = {
    PyModuleDef_HEAD_INIT, "perf3_native", "p3_trim 的 CPython 原生绑定", -1,
    native_methods, NULL, NULL, NULL, NULL,
};

PyMODINIT_FUNC PyInit_perf3_native(void) {
    return PyModule_Create(&native_module);
}
