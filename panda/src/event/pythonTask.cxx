/**
 * PANDA 3D SOFTWARE
 * Copyright (c) Carnegie Mellon University.  All rights reserved.
 *
 * All use of this software is subject to the terms of the revised BSD
 * license.  You should have received a copy of this license along
 * with this source code in a file named "LICENSE."
 *
 * @file pythonTask.cxx
 * @author drose
 * @date 2008-09-16
 */

#include "pythonTask.h"
#include "pnotify.h"
#include "config_event.h"

#ifdef HAVE_PYTHON
#include "py_panda.h"

#include "pythonThread.h"
#include "asyncTaskManager.h"
#include "asyncFuture_ext.h"
#include "pmutex.h"
#include "mutexHolder.h"
#include "pvector.h"

TypeHandle PythonTask::_type_handle;

#ifndef CPPPARSER
extern struct Dtool_PyTypedObject Dtool_TypedReferenceCount;
extern struct Dtool_PyTypedObject Dtool_AsyncFuture;
extern struct Dtool_PyTypedObject Dtool_PythonTask;
#endif

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
// PythonTask references released on a thread that did not hold the GIL.
// PythonTask::unref() cannot simply take the GIL: it may run on a task chain
// thread that holds the AsyncTaskManager lock, while the GIL's owner is
// waiting on that same lock.  Instead, the references are stored here and
// released by the next PythonTask that runs holding the GIL, or by the main
// thread when it next gets around to it, whichever is first.
static Mutex deferred_unref_lock("PythonTask::deferred_unref");
static pvector<const PythonTask *> deferred_unrefs;
static bool deferred_unref_scheduled = false;

/**
 * Releases any references stored by defer_unref().  Assumes the GIL is held.
 */
static void
do_deferred_unrefs() {
  pvector<const PythonTask *> tasks;
  {
    MutexHolder holder(deferred_unref_lock);
    tasks.swap(deferred_unrefs);
  }
  for (const PythonTask *task : tasks) {
    unref_delete(task);
  }
}

/**
 * Called by Python in the main thread, with the GIL held, some time after
 * defer_unref() was called.
 */
static int
deferred_unref_callback(void *) {
  {
    MutexHolder holder(deferred_unref_lock);
    deferred_unref_scheduled = false;
  }
  do_deferred_unrefs();
  return 0;
}

/**
 * Schedules the indicated reference to be released by a thread that is
 * holding the GIL.  May be called without the GIL.
 */
static void
defer_unref(const PythonTask *task) {
  bool schedule;
  {
    MutexHolder holder(deferred_unref_lock);
    deferred_unrefs.push_back(task);
    schedule = !deferred_unref_scheduled;
    deferred_unref_scheduled = true;
  }

  // Python only has a small queue for these, so schedule a single call for
  // the whole list.  If it is full, we simply try again next time.
  if (schedule && Py_AddPendingCall(&deferred_unref_callback, nullptr) != 0) {
    MutexHolder holder(deferred_unref_lock);
    deferred_unref_scheduled = false;
  }
}
#endif  // HAVE_THREADS && !SIMPLE_THREADS

/**
 *
 */
PythonTask::
PythonTask(PyObject *func_or_coro, std::string name) :
  AsyncTask(std::move(name)),
  _function(nullptr),
  _upon_death(nullptr),
  _owner(nullptr),
  _exception(nullptr),
  _exc_value(nullptr),
  _exc_traceback(nullptr),
  _generator(nullptr),
  _fut_waiter(nullptr),
  _append_task(true),
  _ignore_return(false),
  _registered_to_owner(false),
  _retrieved_exception(false) {

  nassertv(func_or_coro != nullptr);
  if (func_or_coro == Py_None || PyCallable_Check(func_or_coro)) {
    _function = Py_NewRef(func_or_coro);
  }
  else if (PyCoro_CheckExact(func_or_coro) ||
           PyGen_CheckExact(func_or_coro) ||
           PyType_IsSubtype(Py_TYPE(func_or_coro), &PyCoro_Type)) {
    // We also allow passing in a coroutine or something emulating it.
    _generator = Py_NewRef(func_or_coro);
  }
  else {
    nassert_raise("Invalid function passed to PythonTask");
  }

  set_upon_death(Py_None);
  set_owner(Py_None);

  __dict__ = PyDict_New();

#if !defined(SIMPLE_THREADS) && defined(WITH_THREAD) && PY_VERSION_HEX < 0x03090000
  // Ensure that the Python threading system is initialized and ready to go.
  // WITH_THREAD symbol defined within Python.h
  // PyEval_InitThreads is now a deprecated no-op in Python 3.9+
  PyEval_InitThreads();
#endif
}

/**
 * Assumes the GIL is held, which unref() makes sure of.
 */
PythonTask::
~PythonTask() {
  // If the coroutine threw an exception, and there was no opportunity to
  // handle it, let the user know.
  if (_exception != nullptr && !_retrieved_exception) {
    task_cat.error()
      << *this << " exception was never retrieved:\n";
    PyErr_Restore(_exception, _exc_value, _exc_traceback);
    PyErr_Print();
    PyErr_Restore(nullptr, nullptr, nullptr);
    _exception = nullptr;
    _exc_value = nullptr;
    _exc_traceback = nullptr;
  }

  PyObject *self = __self__;
  if (self != nullptr) {
    PyObject_GC_UnTrack(self);
    __self__ = nullptr;
    Py_DECREF(self);
  }

  // All of these may have already been cleared by __clear__.
  Py_XDECREF(_function);
  for (PyObject *arg : _args) {
    Py_DECREF(arg);
  }
  Py_XDECREF(__dict__);
  Py_XDECREF(_exception);
  Py_XDECREF(_exc_value);
  Py_XDECREF(_exc_traceback);
  Py_XDECREF(_generator);
  Py_XDECREF(_owner);
  Py_XDECREF(_upon_death);
}

/**
 * Replaces the function that is called when the task runs.  The parameter
 * should be a Python callable object.
 */
void PythonTask::
set_function(PyObject *function) {
  Py_XSETREF(_function, Py_NewRef(function));

  if (_function != Py_None && !PyCallable_Check(_function)) {
    nassert_raise("Invalid function passed to PythonTask");
  }
}

/**
 * Replaces the argument list that is passed to the task function.  The
 * parameter should be a tuple or list of arguments, or None to indicate the
 * empty list.
 */
void PythonTask::
set_args(PyObject *args, bool append_task) {
  pvector<PyObject *> old_args = std::exchange(_args, {});

  if (PySequence_Check(args)) {
    Py_ssize_t len = PySequence_Size(args);
    _args.resize(len);

    for (Py_ssize_t i = 0; i < len; ++i) {
      _args[i] = PySequence_GetItem(args, i);
    }
  }
  else if (args != Py_None) {
    nassert_raise("Invalid args passed to PythonTask");
    return;
  }

  for (PyObject *old_arg : old_args) {
    Py_DECREF(old_arg);
  }

  _append_task = append_task;
}

/**
 * Returns the argument list that is passed to the task function.
 */
PyObject *PythonTask::
get_args() {
  // If we want to append the task, we have to create a new tuple with space
  // for one more at the end.  We have to do this dynamically each time, to
  // avoid storing the task itself in its own arguments list, and thereby
  // creating a cyclical reference.

  size_t num_args = _args.size();
  PyObject *result = PyTuple_New(num_args + _append_task);
  for (size_t i = 0; i < num_args; ++i) {
    PyTuple_SET_ITEM(result, i, Py_NewRef(_args[i]));
  }

  if (_append_task) {
    // Check whether we have a Python wrapper.  This is not the case if the
    // object has been created by C++ and never been exposed to Python code.
    if (__self__ == nullptr) {
      // A __self__ instance does not exist, let's create one now.
      this->ref();
      __self__ = DTool_CreatePyInstance(this, Dtool_PythonTask, true, false);
    }

    PyTuple_SET_ITEM(result, num_args, Py_NewRef(__self__));
  }
  return result;
}

/**
 * Replaces the function that is called when the task finishes.  The parameter
 * should be a Python callable object.
 */
void PythonTask::
set_upon_death(PyObject *upon_death) {
  Py_XSETREF(_upon_death, Py_NewRef(upon_death));

  if (_upon_death != Py_None && !PyCallable_Check(_upon_death)) {
    nassert_raise("Invalid upon_death function passed to PythonTask");
  }
}

/**
 * Specifies a Python object that serves as the "owner" for the task.  This
 * owner object must have two methods: _addTask() and _clearTask(), which will
 * be called with one parameter, the task object.
 *
 * owner._addTask() is called when the task is added into the active task
 * list, and owner._clearTask() is called when it is removed.
 */
void PythonTask::
set_owner(PyObject *owner) {
#ifndef NDEBUG
  if (owner != Py_None) {
    PyObject *add = PyObject_GetAttrString(owner, "_addTask");
    PyErr_Clear();
    PyObject *clear = PyObject_GetAttrString(owner, "_clearTask");
    PyErr_Clear();

    bool valid_add = false;
    if (add != nullptr) {
      valid_add = PyCallable_Check(add);
      Py_DECREF(add);
    }
    bool valid_clear = false;
    if (clear != nullptr) {
      valid_clear = PyCallable_Check(clear);
      Py_DECREF(clear);
    }

    if (!valid_add || !valid_clear) {
      Dtool_Raise_TypeError("owner object should have _addTask and _clearTask methods");
      return;
    }
  }
#endif

  if (_owner != nullptr && _owner != Py_None && _state != S_inactive) {
    unregister_from_owner();
  }

  Py_XSETREF(_owner, Py_NewRef(owner));

  if (_owner != Py_None && _state != S_inactive) {
    register_to_owner();
  }
}

/**
 * Returns the result of this task's execution, as set by set_result() within
 * the task or returned from a coroutine added to the task manager.  If an
 * exception occurred within this task, it is raised instead.
 */
PyObject *PythonTask::
get_result() const {
  nassertr(done(), nullptr);

  if (_exception == nullptr) {
    // The result of the call is stored in _exc_value.
    return Py_XNewRef(_exc_value);
  }
  else {
    _retrieved_exception = true;
    PyErr_Restore(Py_NewRef(_exception), Py_XNewRef(_exc_value), Py_XNewRef(_exc_traceback));
    return nullptr;
  }
}

/**
 * If an exception occurred during execution of this task, returns it.  This
 * is only set if this task returned a coroutine or generator.
 */
/*PyObject *PythonTask::
exception() const {
  if (_exception == nullptr) {
    return Py_NewRef(Py_None);
  }
  else if (_exc_value == nullptr || _exc_value == Py_None) {
    return PyObject_CallNoArgs(_exception);
  }
  else if (PyTuple_Check(_exc_value)) {
    return PyObject_Call(_exception, _exc_value, nullptr);
  }
  else {
    return PyObject_CallOneArg(_exception, _exc_value);
  }
}*/

/**
 * Maps from an expression like "task.attr_name = v". This is customized here
 * so we can support some traditional task interfaces that supported directly
 * assigning certain values.  We also support adding arbitrary data to the
 * Task object.
 */
int PythonTask::
__setattr__(PyObject *self, PyObject *attr, PyObject *v) {
  if (!PyUnicode_Check(attr)) {
    PyErr_Format(PyExc_TypeError,
                 "attribute name must be string, not '%.200s'",
                 Py_TYPE(attr)->tp_name);
    return -1;
  }

  PyObject *descr = _PyType_Lookup(Py_TYPE(self), attr);
  if (descr != nullptr) {
    descrsetfunc f = Py_TYPE(descr)->tp_descr_set;
    if (f != nullptr) {
      return f(descr, self, v);
    }
  }

  if (task_cat.is_debug()) {
    PyObject *str = PyObject_Repr(v);
    task_cat.debug()
      << *this << ": task."
      << PyUnicode_AsUTF8(attr) << " = "
      << PyUnicode_AsUTF8(str) << "\n";
    Py_DECREF(str);
  }

  return PyDict_SetItem(__dict__, attr, v);
}

/**
 * Maps from an expression like "del task.attr_name". This is customized here
 * so we can support some traditional task interfaces that supported directly
 * assigning certain values.  We also support adding arbitrary data to the
 * Task object.
 */
int PythonTask::
__delattr__(PyObject *self, PyObject *attr) {
  if (PyObject_GenericSetAttr(self, attr, nullptr) == 0) {
    return 0;
  }

  if (!PyErr_ExceptionMatches(PyExc_AttributeError)) {
    return -1;
  }

  PyErr_Clear();

  if (PyDict_DelItem(__dict__, attr) == -1) {
    // PyDict_DelItem does not raise an exception.
    PyErr_Format(PyExc_AttributeError,
                 "'PythonTask' object has no attribute '%U'",
                 attr);
    return -1;
  }

  return 0;
}

/**
 * Maps from an expression like "task.attr_name". This is customized here so
 * we can support some traditional task interfaces that supported directly
 * querying certain values.  We also support adding arbitrary data to the Task
 * object.
 */
PyObject *PythonTask::
__getattribute__(PyObject *self, PyObject *attr) const {
  // We consult the instance dict first, since the user may have overridden a
  // method or something.
  PyObject *item;
  if (PyDict_GetItemRef(__dict__, attr, &item) != 0) {
    return item;
  }

  return PyObject_GenericGetAttr(self, attr);
}

/**
 * Called by Python to implement cycle detection.
 */
int PythonTask::
__traverse__(visitproc visit, void *arg) {
  Py_VISIT(__self__);
  Py_VISIT(_function);
  for (PyObject *task_arg : _args) {
    Py_VISIT(task_arg);
  }
  Py_VISIT(_upon_death);
  Py_VISIT(_owner);
  Py_VISIT(__dict__);
  Py_VISIT(_generator);
  return 0;
}

/**
 * Called by Python to implement cycle breaking.
 */
int PythonTask::
__clear__() {
  Py_CLEAR(_function);
  {
    pvector<PyObject *> old_args = std::exchange(_args, {});
    for (PyObject *arg : old_args) {
      Py_DECREF(arg);
    }
  }
  Py_CLEAR(_upon_death);
  Py_CLEAR(_owner);
  Py_CLEAR(__dict__);
  Py_CLEAR(_generator);

  Py_CLEAR(__self__);
  return 0;
}

/**
 * Releases a reference to the task.  This may be called by any thread, with or
 * without the GIL, and regardless of which locks are being held.
 *
 * Without the GIL, the reference is only released right away if at least two
 * others remain.  Otherwise, it is handed off to a thread that does hold the
 * GIL.  This means that the reference count only ever drops to 1 or 0, and the
 * task is only ever destructed, with the GIL held.
 */
bool PythonTask::
unref() const {
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
  if (!PyGILState_Check()) {
    // In most cases, there are enough other references that we don't need to
    // look at the Python wrapper or destroy the task, so we don't need the GIL.
    if (unref_if_above(2)) {
      return true;
    }

    // The last reference may be dropped by any thread, in particular by a
    // task chain thread at the end of AsyncTaskChain::service_one_task(),
    // which holds the manager lock.  Blocking on the GIL there can deadlock
    // against a thread that holds the GIL and is waiting on the manager lock.
    if (Py_IsInitialized()) {
      defer_unref(this);
    }
    // Otherwise, the interpreter has already been finalized; too late to
    // release Python references.  Leak them.
    return true;
  }
#endif

  if (!AsyncTask::unref()) {
    // It was cleaned up by the Python garbage collector.
    return false;
  }

  // If the last reference to the object is the one being held by Python,
  // check whether the Python wrapper itself is also at a refcount of 1.
  if (get_ref_count() == 1) {
    // Check whether we have a Python wrapper.  This is not the case if the
    // object has been created by C++ and never been exposed to Python code.
    PyObject *self = __self__;
    if (self != nullptr) {
      int ref_count = Py_REFCNT(self);
      assert(ref_count > 0);
      if (ref_count == 1) {
        // The last reference to the Python wrapper is being held by us.
        // Break the reference cycle and allow the object to go away.
        if (!AsyncTask::unref()) {
          PyObject_GC_UnTrack(self);
          ((Dtool_PyInstDef *)self)->_memory_rules = false;
          __self__ = nullptr;
          Py_DECREF(self);

          // Let the caller destroy the object.
          return false;
        }
      }
    }
  }
  return true;
}

/**
 * Cancels this task.
 *
 * If the task is a coroutine, this causes a CancelledError to be raised at
 * the point where it is suspended, or where it next suspends.  If it is
 * awaiting a future, that future is cancelled as well; use shield() to
 * prevent that.  The coroutine may catch the exception in order to clean up
 * or even to carry on, so it is not necessarily done when this returns.
 *
 * This only applies to a future that is being awaited.  A coroutine that is
 * running in another thread, and that is blocking on the result() of a
 * future, is not interrupted, nor is that future cancelled; the coroutine
 * gets the CancelledError at its next await.
 *
 * If the task is not a coroutine, this is equivalent to remove().
 */
bool PythonTask::
cancel() {
  AsyncTaskManager *manager = _manager;
  if (manager != nullptr) {
    if (task_cat.is_debug()) {
      task_cat.debug()
        << "Cancelling " << *this << "\n";
    }

    // We need the GIL in order to look at the future that the task is waiting
    // on.  Get it first, since we may not wait for it while holding the
    // manager lock.
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_STATE gstate;
    gstate = PyGILState_Ensure();
#endif

    bool cancelled = false;
    PyObject *fut_waiter = nullptr;
    {
      MutexHolder holder(manager->_lock);

      AsyncTaskChain *chain = _chain;
      nassertd(chain == nullptr || chain->_manager == manager) {
        chain = nullptr;
      }

      if (chain == nullptr) {
        // The task is not on a chain, see AsyncTask::remove().
      }
      else if (_state != S_awaiting && _generator == nullptr) {
        // This is not a coroutine, so this is equivalent to remove().
        cancelled = chain->do_remove(this, true);
        if (!cancelled && task_cat.is_debug()) {
          task_cat.debug()
            << "  (unable to cancel " << *this << ")\n";
        }
      }
      else {
        if (_state == S_sleeping) {
          // Don't make it wait out its delay before it gets the bad news.
          chain->do_wake(this, true);
        }

        // Flag that a CancelledError needs to be delivered to the task.  Do
        // this before we cancel the future that it is waiting on, since that
        // may wake up the task in another thread right away.
        //
        // If the task is running right now, it may be about to start awaiting
        // a future that we can't see yet.  In that case it will see the flag
        // as soon as it does, and cancel that future by itself.
        LightMutexHolder holder(_cancel_lock);
        _must_cancel = true;
        fut_waiter = Py_XNewRef(_fut_waiter);
        cancelled = true;
      }
    }

    if (fut_waiter != nullptr) {
      // Cancel the future that this task is waiting on.  Note that we do this
      // without holding the manager lock, since this operation may also grab
      // it.  If the future ignores the cancellation, the task remains waiting
      // on it, and will get the CancelledError when it is eventually done.
      cancel_fut_waiter(fut_waiter);
      Py_DECREF(fut_waiter);
    }

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_Release(gstate);
#endif
    return cancelled;
  }

  return false;
}

/**
 * Override this function to return true if the task can be successfully
 * executed, false if it cannot.  Mainly intended as a sanity check when
 * attempting to add the task to a task manager.
 *
 * This function is called with the lock held.
 */
bool PythonTask::
is_runnable() {
  return _function != Py_None;
}

/**
 * Override this function to do something useful for the task.
 *
 * This function is called with the lock *not* held.
 */
AsyncTask::DoneStatus PythonTask::
do_task() {
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
  // Use PyGILState to protect this asynchronous call.
  PyGILState_STATE gstate;
  gstate = PyGILState_Ensure();

  // Also release any references left over from threads that dropped them
  // without holding the GIL; see unref().
  do_deferred_unrefs();
#endif

  DoneStatus result = do_python_task();

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
  PyGILState_Release(gstate);
#endif

  return result;
}

/**
 * The Python calls that implement do_task().  This function is separate so we
 * can acquire the Python interpretor lock while it runs.
 */
AsyncTask::DoneStatus PythonTask::
do_python_task() {
  PyObject *result = nullptr;

  // Are we waiting for a future to finish?  Short-circuit all the logic below
  // by simply calling done().
  {
    // Hold our own reference for the duration.
    PyObject *fut_waiter = get_fut_waiter();
    if (fut_waiter != nullptr) {
      PyObject *is_done = PyObject_CallMethod(fut_waiter, "done", nullptr);
      if (is_done == nullptr) {
        Py_DECREF(fut_waiter);
        return DS_interrupt;
      }
      bool done = PyObject_IsTrue(is_done);
      Py_DECREF(is_done);

      if (!done) {
        // Nope.  If this is one of our own futures, we are still on its list
        // of waiting tasks, so we were woken up for some other reason and can
        // go back to sleep.  Otherwise, we have to ask again next frame.  The
        // latter is also the case if we are not on a chain, see below.
        DoneStatus status = DS_cont;
        if (_chain != nullptr && DtoolInstance_Check(fut_waiter)) {
          AsyncFuture *fut = (AsyncFuture *)DtoolInstance_UPCAST(fut_waiter, Dtool_AsyncFuture);
          if (fut != nullptr && !fut->done()) {
            status = DS_await;
          }
        }
        Py_DECREF(fut_waiter);
        return status;
      }
      Py_DECREF(fut_waiter);

      // Only this thread can set it to something else, so we don't need to
      // check whether it is still the same future.
      Py_XDECREF(clear_fut_waiter());
    }
  }

  if (_generator == nullptr) {
    // We are calling the function directly.
    nassertr(_function != nullptr, DS_interrupt);

    size_t nargs = _args.size();
    PyObject **args = (PyObject **)alloca(sizeof(PyObject *) * (nargs + 2)) + 1;
    std::copy(_args.begin(), _args.end(), args);

    if (_append_task) {
      // Check whether we have a Python wrapper.  This is not the case if the
      // object has been created by C++ and never been exposed to Python code.
      if (__self__ == nullptr) {
        // A __self__ instance does not exist, let's create one now.
        ref();
        __self__ = DTool_CreatePyInstance(this, Dtool_PythonTask, true, false);
      }
      args[nargs++] = __self__;
    }
    result = PythonThread::call_python_func(_function, args, nargs | PY_VECTORCALL_ARGUMENTS_OFFSET);

    if (result != nullptr && PyGen_Check(result)) {
      // The function has yielded a generator.  We will call into that
      // henceforth, instead of calling the function from the top again.
      if (task_cat.is_debug()) {
        PyObject *str = PyObject_ASCII(_function);
        task_cat.debug()
          << PyUnicode_AsUTF8(str) << " in " << *this
          << " yielded a generator.\n";
        Py_DECREF(str);
      }
      _generator = result;
      result = nullptr;

    } else if (result != nullptr && Py_TYPE(result)->tp_as_async != nullptr) {
      // The function yielded a coroutine, or something of the sort.
      if (task_cat.is_debug()) {
        PyObject *str = PyObject_ASCII(_function);
        PyObject *str2 = PyObject_ASCII(result);
        task_cat.debug()
          << PyUnicode_AsUTF8(str) << " in " << *this
          << " yielded an awaitable: " << PyUnicode_AsUTF8(str2) << "\n";
        Py_DECREF(str);
        Py_DECREF(str2);
      }
      if (PyObject_TypeCheck(result, &PyCoro_Type)) {
        // If a coroutine, am_await is possible but senseless, since we can
        // just call send(None) on the coroutine itself.
        _generator = result;
      } else {
        unaryfunc await = Py_TYPE(result)->tp_as_async->am_await;
        _generator = await(result);
        Py_DECREF(result);
      }
      result = nullptr;
    }
  }

  if (_generator != nullptr) {
    // Check and clear the flag in one step, so that a cancel() that comes in
    // right after this is not lost, but results in another CancelledError.
    if (!take_cancel()) {
      // We are calling a generator.  Use "send" rather than PyIter_Next since
      // we need to be able to read the value from a StopIteration exception.
      PyObject *func = PyObject_GetAttrString(_generator, "send");
      if (func != nullptr) {
        result = PyObject_CallOneArg(func, Py_None);
        Py_DECREF(func);
      } else {
        // It has no send(), just call next() directly.
        nassertr(Py_TYPE(_generator)->tp_iternext != nullptr, DS_interrupt);
        PyErr_Clear();
        result = Py_TYPE(_generator)->tp_iternext(_generator);
      }
    } else {
      // Throw a CancelledError into the generator.
      PyObject *exc_type = Extension<AsyncFuture>::get_cancelled_error_type();
      result = throw_into_generator(PyObject_CallNoArgs(exc_type));
    }

    // Catch a generator trying to yield itself.  This doesn't detect deeper
    // circular loops yet.
    while (result != nullptr && DtoolInstance_Check(result) &&
           (AsyncFuture *)DtoolInstance_UPCAST(result, Dtool_AsyncFuture) == (AsyncFuture *)this) {
      Py_DECREF(result);
      PyObject *exc = PyObject_CallFunction(PyExc_RuntimeError, "s", "a task cannot await itself");
      result = throw_into_generator(exc);
    }

    if (result == nullptr) {
      // An error happened.  If StopIteration, that indicates the task has
      // returned.  Otherwise, we need to save it so that it can be re-raised
      // in the function that awaited this task.
      Py_DECREF(_generator);
      _generator = nullptr;

#if PY_VERSION_HEX >= 0x030D0000 // Python 3.13
      // Python 3.13 does not support _PyGen_FetchStopIterationValue anymore.
      if (PyErr_ExceptionMatches(PyExc_StopIteration)) {
        PyObject *exc = PyErr_GetRaisedException();
        result = ((PyStopIterationObject *)exc)->value;
        if (result == nullptr) {
          result = Py_None;
        }
        result = Py_NewRef(result);
        Py_DECREF(exc);
#else
      if (_PyGen_FetchStopIterationValue(&result) == 0) {
#endif
        PyErr_Clear();

        if (take_cancel()) {
          // Task was cancelled right before finishing.  Make sure it is not
          // getting rerun or marked as successfully completed.
          if (task_cat.is_debug()) {
            task_cat.debug()
              << *this << " was cancelled right before it finished.\n";
          }
          Py_DECREF(result);
          return DS_cancel;
        }

        // If we passed a coroutine into the task, eg. something like:
        //   taskMgr.add(my_async_function())
        // then we cannot rerun the task, so the return value is always
        // assumed to be DS_done.  Instead, we pass the return value to the
        // result of the `await` expression.
        if (_function == nullptr) {
          if (task_cat.is_debug()) {
            task_cat.debug()
              << *this << " received StopIteration from coroutine.\n";
          }
          // Store the result in _exc_value because that's not used anyway.
          Py_XDECREF(_exc_value);
          _exc_value = result;
          return DS_done;
        }

      } else if (PyErr_ExceptionMatches(Extension<AsyncFuture>::get_cancelled_error_type())) {
        // Someone cancelled the coroutine, and it did not bother to handle it,
        // so we should consider it cancelled.
        if (task_cat.is_debug()) {
          task_cat.debug()
            << *this << " was cancelled and did not catch CancelledError.\n";
        }
        PyErr_Clear();
        return DS_cancel;

      } else if (_function == nullptr) {
        // We got an exception.  If this is a scheduled coroutine, we will
        // keep it and instead throw it into whatever 'awaits' this task.
        // Otherwise, fall through and handle it the regular way.
        Py_XDECREF(_exception);
        Py_XDECREF(_exc_value);
        Py_XDECREF(_exc_traceback);
        PyErr_Fetch(&_exception, &_exc_value, &_exc_traceback);
        _retrieved_exception = false;

        if (task_cat.is_debug()) {
          if (_exception != nullptr && Py_IS_TYPE(_exception, &PyType_Type)) {
            task_cat.debug()
              << *this << " received " << ((PyTypeObject *)_exception)->tp_name << " from coroutine.\n";
          } else {
            task_cat.debug()
              << *this << " received exception from coroutine.\n";
          }
        }

        // Tell the task chain we want to kill ourselves.  We indicate this is
        // a "clean exit" because we still want to run the done callbacks on
        // exception.
        return DS_done;
      }

    } else if (result == Py_None) {
      // Bare yield from a coroutine means to continue next frame.
      Py_DECREF(result);
      return DS_cont;

    } else if (DtoolInstance_Check(result)) {
      // We are waiting for an AsyncFuture (eg. other task) to finish.
      AsyncFuture *fut = (AsyncFuture *)DtoolInstance_UPCAST(result, Dtool_AsyncFuture);
      if (fut != nullptr) {
        // Suspend execution of this task until this other task has completed.
        DoneStatus status = DS_await;
        if (fut->done()) {
          // It was completed after it was yielded to us (or a generator
          // yielded a future that was already done).  There is nothing to
          // wait for and nobody would wake us up, so just continue at the
          // next opportunity.
          if (task_cat.is_debug()) {
            task_cat.debug()
              << *this << " would await <" << *fut << ">, were it not already done.\n";
          }
          Py_DECREF(result);
          return DS_cont;
        }
        else {
          if (fut->is_task()) {
            // This is actually a task, do we need to schedule it with the
            // manager?  This allows doing something like
            //   await Task.pause(1.0)
            // directly instead of having to do:
            //   await taskMgr.add(Task.pause(1.0))
            // The task may be finishing in another thread right now, so we
            // can't use is_alive() to decide this.
            AsyncTask *task = (AsyncTask *)fut;
            MutexHolder holder(_manager->_lock);
            if (task->_state == AsyncTask::S_inactive &&
                task->_manager == nullptr &&
                !task->done()) {
              _manager->do_add(task);
            }
          }
          if (_chain == nullptr) {
            // We are not on a chain of our own, but running inside an
            // AsyncTaskSequence.  That is what would have to be woken up when
            // the future is done, but the future has no way to find it from
            // us, so we check on the future every frame instead.
            if (task_cat.is_debug()) {
              task_cat.debug()
                << *this << " is now polling <" << *fut << ">.\n";
            }
            status = DS_cont;
          }
          else if (fut->add_waiting_task(this)) {
            if (task_cat.is_debug()) {
              task_cat.debug()
                << *this << " is now awaiting <" << *fut << ">.\n";
            }
          } else {
            // The task is already done.  Continue at next opportunity.
            if (task_cat.is_debug()) {
              task_cat.debug()
                << *this << " would await <" << *fut << ">, were it not already done.\n";
            }
            Py_DECREF(result);
            return DS_cont;
          }
        }
        // Store the Python object in case we need to cancel it (it may be a
        // subclass of AsyncFuture that overrides cancel() from Python)
        set_fut_waiter(result);
        if (PyErr_Occurred()) {
          // We were cancelled while we were running, and the future raised an
          // exception when that was passed on to it.
          return DS_interrupt;
        }
        return status;
      }
    } else {
      // We are waiting for a non-Panda future to finish.  We currently
      // implement this by checking every frame whether the future is done.
      PyObject *check = PyObject_GetAttrString(result, "_asyncio_future_blocking");
      if (check != nullptr && check != Py_None) {
        Py_DECREF(check);
        // Next frame, check whether this future is done.
        PyObject *fut_done = PyObject_GetAttrString(result, "done");
        if (fut_done == nullptr || !PyCallable_Check(fut_done)) {
          Py_XDECREF(fut_done);
          task_cat.error()
            << "future.done is not callable\n";
          return DS_interrupt;
        }
        if (task_cat.is_debug()) {
          PyObject *str = PyObject_ASCII(result);
          task_cat.debug()
            << *this << " is now polling " << PyUnicode_AsUTF8(str) << ".done()\n";
          Py_DECREF(str);
        }
        Py_DECREF(fut_done);
        set_fut_waiter(result);
        if (PyErr_Occurred()) {
          return DS_interrupt;
        }
        return DS_cont;
      }
      PyErr_Clear();
      Py_XDECREF(check);
    }
  }

  if (result == nullptr) {
    if (PyErr_Occurred() && PyErr_ExceptionMatches(PyExc_SystemExit)) {
      // Don't print an error message for SystemExit.  Or rather, make it a
      // debug message.
      if (task_cat.is_debug()) {
        task_cat.debug()
          << "SystemExit occurred in " << *this << "\n";
      }
    } else {
      task_cat.error()
        << "Exception occurred in " << *this << "\n";
    }
    return DS_interrupt;
  }

  if (result == Py_None || _ignore_return) {
    Py_DECREF(result);
    return DS_done;
  }

  if (PyLong_Check(result)) {
    long retval = PyLong_AS_LONG(result);

    switch (retval) {
    case DS_again:
      Py_XDECREF(_generator);
      _generator = nullptr;
      [[fallthrough]];

    case DS_done:
    case DS_cont:
    case DS_pickup:
    case DS_exit:
    case DS_pause:
    case DS_cancel:
      // Legitimate value.
      Py_DECREF(result);
      return (DoneStatus) retval;

    case -1:
      // Legacy value.
      Py_DECREF(result);
      return DS_done;

    default:
      // Unexpected value.
      break;
    }
  }

  // This is unfortunate, but some are returning task.done, which nowadays
  // conflicts with the AsyncFuture method.  Check if that is being returned.
  PyMethodDef *meth = nullptr;
  if (PyCFunction_Check(result)) {
    meth = ((PyCFunctionObject *)result)->m_ml;
  } else if (Py_IS_TYPE(result, &PyMethodDescr_Type)) {
    meth = ((PyMethodDescrObject *)result)->d_method;
  }

  if (meth != nullptr && strcmp(meth->ml_name, "done") == 0) {
    Py_DECREF(result);
    return DS_done;
  }

  std::ostringstream strm;
  PyObject *str = PyObject_ASCII(result);
  if (str == nullptr) {
    str = PyUnicode_FromString("<repr error>");
  }
  strm
    << *this << " returned " << PyUnicode_AsUTF8(str);
  Py_DECREF(str);
  Py_DECREF(result);
  std::string message = strm.str();
  nassert_raise(message);

  return DS_interrupt;
}

/**
 * Override this function to do something useful when the task has been added
 * to the active queue.
 *
 * This function is called with the lock *not* held.
 */
void PythonTask::
upon_birth(AsyncTaskManager *manager) {
  AsyncTask::upon_birth(manager);
  register_to_owner();
}

/**
 * Override this function to do something useful when the task has been
 * removed from the active queue.  The parameter clean_exit is true if the
 * task has been removed because it exited normally (returning DS_done), or
 * false if it was removed for some other reason (e.g.
 * AsyncTaskManager::remove()).  By the time this method is called, _manager
 * may have been cleared, so the parameter manager indicates the original
 * AsyncTaskManager that owned this task.
 *
 * This function is called with the lock *not* held.
 */
void PythonTask::
upon_death(AsyncTaskManager *manager, bool clean_exit) {
  AsyncTask::upon_death(manager, clean_exit);

  // A cancellation that was never delivered is no longer of interest.
  take_cancel();

  // If we were polling something when we were removed, get rid of it.
  //TODO: should we call cancel() on it?
  PyObject *fut_waiter = clear_fut_waiter();
  if (fut_waiter != nullptr || _upon_death != Py_None) {
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_STATE gstate;
    gstate = PyGILState_Ensure();
#endif

    if (fut_waiter != nullptr) {
      Py_DECREF(fut_waiter);
    }

    if (_upon_death != Py_None) {
      call_function(_upon_death);
    }

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_Release(gstate);
#endif
  }
  unregister_from_owner();
}

/**
 * Tells the owner we are now his task.
 */
void PythonTask::
register_to_owner() {
  if (_owner != Py_None && !_registered_to_owner) {
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    // Use PyGILState to protect this asynchronous call.
    PyGILState_STATE gstate;
    gstate = PyGILState_Ensure();
#endif

    _registered_to_owner = true;
    call_owner_method("_addTask");

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_Release(gstate);
#endif
  }
}

/**
 * Tells the owner we are no longer his task.
 */
void PythonTask::
unregister_from_owner() {
  // make sure every call to _clearTask corresponds to a call to _addTask
  if (_owner != Py_None && _registered_to_owner) {
#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    // Use PyGILState to protect this asynchronous call.
    PyGILState_STATE gstate;
    gstate = PyGILState_Ensure();
#endif

    _registered_to_owner = false;
    call_owner_method("_clearTask");

#if defined(HAVE_THREADS) && !defined(SIMPLE_THREADS)
    PyGILState_Release(gstate);
#endif
  }
}

/**
 * Calls the indicated method name on the given object, if defined, passing in
 * the task object as the only parameter.
 */
void PythonTask::
call_owner_method(const char *method_name) {
  if (_owner != Py_None) {
    PyObject *func = PyObject_GetAttrString(_owner, (char *)method_name);
    if (func == nullptr) {
      task_cat.error()
        << "Owner object added to " << *this << " has no method "
        << method_name << "().\n";

    } else {
      call_function(func);
      Py_DECREF(func);
    }
  }
}

/**
 * Calls the indicated Python function, passing in the task object as the only
 * parameter.
 */
void PythonTask::
call_function(PyObject *function) {
  if (function != Py_None) {
    // Check whether we have a Python wrapper.  This is not the case if the
    // object has been created by C++ and never been exposed to Python code.
    if (__self__ == nullptr) {
      // A __self__ instance does not exist, let's create one now.
      this->ref();
      __self__ = DTool_CreatePyInstance(this, Dtool_PythonTask, true, false);
    }

    PyObject *result = PyObject_CallOneArg(function, __self__);
    Py_XDECREF(result);
  }
}

/**
 * Throws the given exception into the generator, returning the next value it
 * yields, or null with an exception set if it did not yield again.  Steals a
 * reference to the exception.
 */
PyObject *PythonTask::
throw_into_generator(PyObject *exc) {
  if (exc == nullptr) {
    return nullptr;
  }

  PyObject *result = nullptr;
  PyObject *func = PyObject_GetAttrString(_generator, "throw");
  if (func != nullptr) {
    result = PyObject_CallOneArg(func, exc);
    Py_DECREF(func);
  } else {
    // If it has no throw(), assume it propagated the exception.
    PyErr_Clear();
    PyErr_SetObject((PyObject *)Py_TYPE(exc), exc);
  }
  Py_DECREF(exc);
  return result;
}

/**
 * Records the future that this task is about to wait on, stealing a reference
 * to it.  If the task has been cancelled since it was last able to notice,
 * the future is cancelled right away, which may leave a Python exception set.
 *
 * The GIL must be held, but the manager lock must not be.
 */
void PythonTask::
set_fut_waiter(PyObject *fut_waiter) {
  PyObject *old_waiter;
  bool must_cancel;
  {
    LightMutexHolder holder(_cancel_lock);
    old_waiter = std::exchange(_fut_waiter, fut_waiter);
    must_cancel = _must_cancel;
    if (must_cancel) {
      // Our own reference, since we no longer own the one we were passed.
      Py_INCREF(fut_waiter);
    }
  }
  nassertd(old_waiter == nullptr) {
    Py_DECREF(old_waiter);
  }

  if (must_cancel) {
    cancel_fut_waiter(fut_waiter);
    Py_DECREF(fut_waiter);
  }
}

/**
 * Cancels the given future, which a task was waiting on.  The GIL must be
 * held, but the manager lock must not be, since cancelling the future may
 * grab it.
 */
void PythonTask::
cancel_fut_waiter(PyObject *fut_waiter) {
  // Shortcut for unextended AsyncFuture.
  if (Py_IS_TYPE(fut_waiter, Dtool_GetPyTypeObject(&Dtool_AsyncFuture))) {
    AsyncFuture *fut = (AsyncFuture *)DtoolInstance_VOID_PTR(fut_waiter);
    if (!fut->done()) {
      fut->cancel();
    }
  }
  else {
    PyObject *result = PyObject_CallMethod(fut_waiter, "cancel", nullptr);
    Py_XDECREF(result);
  }
}

#endif  // HAVE_PYTHON
