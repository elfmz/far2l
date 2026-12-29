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
