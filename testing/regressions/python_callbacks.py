from native_test import check, section

check('Python callbacks use defaults and release only real references', r'''
#include <cassert>
#include <cstdarg>
#include <cstddef>
#include <initializer_list>
#include <cstdint>
using HANDLE=void*;
using PyGILState_STATE=int;
using PyObject=int;
static int released, invalid, calls, locks;
static int value=7;
static bool failed;
int PyGILState_Ensure(){return ++locks;}
void PyGILState_Release(int){--locks;}
int PyErr_Occurred(){return failed;}
void PyErr_Print(){}
int PyLong_Check(PyObject*){return 1;}
long PyLong_AsLong(PyObject*p){return *p;}
void Py_DECREF(PyObject *p){if (p) ++released; else ++invalid;}
void Py_XDECREF(PyObject *p){if(p)Py_DECREF(p);}
#define PYTHON_LOG(...)
struct Bridge {
    void *pyPluginManager=this;
    PyObject *pycall(const char*,int,va_list){++calls;return failed ? nullptr : &value;}
''' + section('plugins/python/src/python.cpp', '    void vcall(', '} *g_python_holder') + r'''
};
int main(){
    Bridge p;
    for (bool error : {true,false}){
        failed=error;
        p.vcall("v",0);
        assert(p.icall(42,"i",0)==(failed?42:7));
        assert(p.hcall(nullptr,"h",0)==(failed?nullptr:(HANDLE)7));
    }
    assert(!locks && !invalid && released==3 && calls==6);
}
''')

check('Do not call a Python method with an incomplete argument tuple', r'''
#include <cassert>
#include <cstdarg>
#include <cstddef>
#include <initializer_list>
using PyObject = int;
enum Fault { MISSING, NOT_CALLABLE, TUPLE, ARGUMENT, INSERT, CALL_ERROR, OK } fault;
static int calls;
static PyObject method, args, arg, result;
PyObject *acquire(PyObject *o) { assert(*o == 0); ++*o; return o; }
void Py_DECREF(PyObject *o) { assert(o && *o == 1); --*o; }
void Py_XDECREF(PyObject *o) { if (o) Py_DECREF(o); }
PyObject *PyObject_GetAttrString(PyObject *, const char *) {
    return fault == MISSING ? nullptr : acquire(&method);
}
bool PyCallable_Check(PyObject *o) { assert(o == &method); return fault != NOT_CALLABLE; }
PyObject *PyTuple_New(int) { return fault == TUPLE ? nullptr : acquire(&args); }
PyObject *PyLong_FromLong(long) { return fault == ARGUMENT ? nullptr : acquire(&arg); }
int PyTuple_SetItem(PyObject *tuple, int, PyObject *value) {
    assert(tuple && value);
    Py_DECREF(value);  // SetItem takes ownership even on failure.
    return fault == INSERT ? -1 : 0;
}
PyObject *PyObject_CallObject(PyObject *, PyObject *tuple) {
    assert(tuple == &args && args == 1 && method == 1);
    assert(fault == CALL_ERROR || fault == OK);
    ++calls;
    return fault == CALL_ERROR ? nullptr : acquire(&result);
}
struct Bridge {
    PyObject *pyPluginManager = &method;
''' + section('plugins/python/src/python.cpp', '    PyObject *pycall(', '    void vcall(') + r'''
    PyObject *invoke(int count, ...) {
        va_list list;
        va_start(list, count);
        auto *out = pycall("sample", count, list);
        va_end(list);
        return out;
    }
};
int main() {
    Bridge bridge;
    for (auto mode : {MISSING, NOT_CALLABLE, TUPLE, ARGUMENT, INSERT, CALL_ERROR, OK}) {
        fault = mode;
        auto *out = bridge.invoke(1, static_cast<void *>(nullptr));
        assert(out == (mode == OK ? &result : nullptr));
        Py_XDECREF(out);
        assert(method == 0 && args == 0 && arg == 0 && result == 0);
    }
    assert(calls == 2);
}
''')
