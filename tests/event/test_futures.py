from panda3d import core
from asyncio.exceptions import TimeoutError, CancelledError
import pytest
import time
import sys
import weakref

class MockFuture:
    _asyncio_future_blocking = False
    _state = 'PENDING'
    _cancel_return = False
    _result = None

    def __await__(self):
        while self._state == 'PENDING':
            yield self
        return self.result()

    def done(self):
        return self._state != 'PENDING'

    def cancelled(self):
        return self._state == 'CANCELLED'

    def cancel(self):
        return self._cancel_return

    def result(self):
        if self._state == 'CANCELLED':
            raise CancelledError

        return self._result

def check_result(fut, expected):
    """Asserts the result of the future is the expected value."""

    if fut.result() != expected:
        return False

    if sys.version_info < (3, 5):
        return True

    # Make sure that await also returns the values properly
    with pytest.raises(StopIteration) as e:
        next(fut.__await__())
    if e.value.value != expected:
        return False

    return True


def test_future_await_send():
    fut = core.AsyncFuture()

    i = fut.__await__()
    assert i.send(None) == fut
    assert i.send(None) == fut
    assert i.send(None) == fut
    assert i.send(None) == fut

    fut.set_result(123)

    with pytest.raises(StopIteration) as e:
        i.send(None)

    assert e.value.value == 123


def test_future_await_throw():
    fut = core.AsyncFuture()

    i = fut.__await__()
    with pytest.raises(RuntimeError):
        i.throw(RuntimeError)


def test_future_cancelled():
    fut = core.AsyncFuture()

    assert not fut.done()
    assert not fut.cancelled()
    fut.cancel()
    assert fut.done()
    assert fut.cancelled()

    with pytest.raises(CancelledError):
        fut.result()

    # Works more than once
    with pytest.raises(CancelledError):
        fut.result()


def test_future_timeout():
    fut = core.AsyncFuture()

    with pytest.raises(TimeoutError):
        fut.result(0.001)

    # Works more than once
    with pytest.raises(TimeoutError):
        fut.result(0.001)


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
def test_future_wait():
    threading = pytest.importorskip("direct.stdpy.threading")

    fut = core.AsyncFuture()

    # Launch a thread to set the result value.
    def thread_main():
        time.sleep(0.001)
        fut.set_result(None)

    thread = threading.Thread(target=thread_main)

    assert not fut.done()
    thread.start()

    assert fut.result() is None

    assert fut.done()
    assert not fut.cancelled()
    assert fut.result() is None


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
def test_future_wait_timeout():
    threading = pytest.importorskip("direct.stdpy.threading")

    fut = core.AsyncFuture()

    # Launch a thread to set the result value.
    def thread_main():
        time.sleep(0.001)
        fut.set_result(None)

    thread = threading.Thread(target=thread_main)

    assert not fut.done()
    thread.start()

    assert fut.result(1.0) is None

    assert fut.done()
    assert not fut.cancelled()
    assert fut.result() is None


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
def test_future_wait_cancel():
    threading = pytest.importorskip("direct.stdpy.threading")

    fut = core.AsyncFuture()

    # Launch a thread to cancel the future.
    def thread_main():
        time.sleep(0.001)
        fut.cancel()

    thread = threading.Thread(target=thread_main)

    assert not fut.done()
    thread.start()

    with pytest.raises(CancelledError):
        fut.result()

    assert fut.done()
    assert fut.cancelled()
    with pytest.raises(CancelledError):
        fut.result()


def test_task_remove():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task = core.PythonTask(lambda task: task.done)
    task_mgr.add(task)

    assert not task.done()
    task_mgr.remove(task)
    assert not task.is_alive()
    assert task.done()
    assert task.cancelled()

    with pytest.raises(CancelledError):
        task.result()


def test_task_cancel():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task = core.PythonTask(lambda task: task.done)
    task_mgr.add(task)

    assert not task.done()
    task.cancel()
    assert not task.is_alive()
    assert task.done()
    assert task.cancelled()

    with pytest.raises(CancelledError):
        task.result()


def test_task_cancel_during_run():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_during_run")

    def task_main(task):
        task.remove()

        # It won't yet be marked done until after it returns.
        assert not task.done()
        return task.done

    task = core.PythonTask(task_main)
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)
    task_chain.wait_for_tasks()

    assert task.done()
    assert task.cancelled()
    with pytest.raises(CancelledError):
        task.result()


def test_task_return_cancel():
    # A task function that returns DS_cancel ends up cancelled, just as though
    # the task had been removed while it was running.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_return_cancel")
    deaths = []

    def task_main(task):
        return core.AsyncTask.DS_cancel

    task = core.PythonTask(task_main)
    task.set_task_chain(task_chain.name)
    task.set_upon_death(lambda task: deaths.append(task))
    task_mgr.add(task)
    task_chain.poll()

    assert not task.is_alive()
    assert task.done()
    assert task.cancelled()
    assert deaths == [task]
    with pytest.raises(CancelledError):
        task.result()


def test_task_return_cancel_sequence():
    # Returning DS_cancel inside a sequence cancels the sequence.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_return_cancel_sequence")
    ran = []

    def task_main(task):
        ran.append(task.name)
        if task.name == 'second':
            return core.AsyncTask.DS_cancel
        return task.done

    seq = core.AsyncTaskSequence('seq')
    for name in ('first', 'second', 'third'):
        seq.add_task(core.PythonTask(task_main, name))
    seq.set_task_chain(task_chain.name)
    task_mgr.add(seq)

    for i in range(5):
        task_chain.poll()

    assert ran == ['first', 'second']
    assert not seq.is_alive()
    assert seq.done()
    assert seq.cancelled()


def test_task_raise_cancelled():
    # A CancelledError that is raised by a task function is not special: it is
    # an exception like any other, and does not quietly cancel the task.  This
    # is unlike a coroutine, which is cancelled if it lets one escape.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_raise_cancelled")

    other = core.AsyncFuture()
    other.cancel()
    runs = []

    def task_main(task):
        runs.append(len(runs))
        if len(runs) == 1:
            raise CancelledError
        elif len(runs) == 2:
            # This is how it would normally come about.
            other.result()
        return task.done

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    try:
        for i in range(2):
            with pytest.raises(CancelledError):
                task_chain.poll()
            assert len(runs) == i + 1
            assert not task.done()
            assert not task.cancelled()
    finally:
        task.remove()


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
def test_task_cancel_waiting():
    # A coroutine that is blocking on result() in a threaded task chain gets a
    # CancelledError if that future is cancelled, which cancels the task if it
    # does not catch it.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_waiting")
    task_chain.set_num_threads(1)

    fut = core.AsyncFuture()

    async def task_main(task):
        # This will block the thread this task is in until the future is done.
        fut.result()
        return task.done

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    task_chain.start_threads()
    try:
        assert not task.done()
        fut.cancel()
        task.wait()

        assert task.cancelled()
        assert fut.cancelled()

    finally:
        task_chain.stop_threads()


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
@pytest.mark.parametrize('coroutine', (False, True))
def test_task_cancel_blocked(coroutine):
    # Cancelling a task that is blocked on result() in a threaded task chain
    # should not cancel the future, nor interrupt the call, whether or not the
    # task is a coroutine.  Only awaiting a future ties it to the task.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_blocked")
    task_chain.set_num_threads(1)

    fut = core.AsyncFuture()
    later = core.AsyncFuture()
    started = core.AsyncFuture()
    steps = []

    def block(task):
        started.set_result(None)
        steps.append(fut.result())
        return task.done

    if coroutine:
        async def task_main(task):
            block(task)
            # This is the first that the coroutine gets to hear about it.
            try:
                await later
            except CancelledError:
                steps.append('cancelled')
                raise
    else:
        task_main = block

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    task_chain.start_threads()
    try:
        started.wait()
        assert not task.done()
        assert task.cancel()

        # Give it a moment to do the wrong thing.
        task.wait(0.05)
        assert not fut.done()
        assert not task.done()
        assert steps == []

        fut.set_result('result')
        task.wait(10.0)

        assert not fut.cancelled()
        assert task.done()
        assert task.cancelled()
        if coroutine:
            assert steps == ['result', 'cancelled']
            assert later.cancelled()
        else:
            assert steps == ['result']
            assert not later.done()

    finally:
        if not fut.done():
            fut.set_result(None)
        task_chain.stop_threads()


def test_task_cancel_sleeping():
    # Cancelling a coroutine that is waiting out its delay should not have to
    # wait for the delay to elapse.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_sleeping")
    ran = []

    async def task_main():
        ran.append(True)

    task = core.PythonTask(task_main(), 'task_main')
    task.set_task_chain(task_chain.name)
    task.set_delay(1000.0)
    task_mgr.add(task)

    task_chain.poll()
    assert task.state == core.AsyncTask.S_sleeping

    assert task.cancel()
    task_chain.poll()
    assert task.done()
    assert task.cancelled()
    assert not ran


def test_task_cancel_awaiting():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_awaiting")

    fut = core.AsyncFuture()

    async def task_main(task):
        await fut
        return task.done

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    task_chain.poll()
    assert not task.done()

    task_chain.poll()
    assert not task.done()

    task.cancel()
    task_chain.poll()
    assert task.done()
    assert task.cancelled()
    assert fut.done()
    assert fut.cancelled()


def test_task_result():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_result")

    def task_main(task):
        task.set_result(42)

        # It won't yet be marked done until after it returns.
        assert not task.done()
        return core.PythonTask.done

    task = core.PythonTask(task_main)
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)
    task_chain.wait_for_tasks()

    assert task.done()
    assert not task.cancelled()
    assert task.result() == 42


def test_coro_await_coro():
    # Await another coro in a coro.
    fut = core.AsyncFuture()
    async def coro2():
        await fut

    async def coro_main():
        await coro2()

    task = core.PythonTask(coro_main())

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    for i in range(5):
        task_mgr.poll()

    assert not task.done()
    fut.set_result(None)
    task_mgr.poll()
    assert task.done()
    assert not task.cancelled()


def test_coro_await_cancel_resistant_coro():
    # Await another coro in a coro, but cancel the outer.
    fut = core.AsyncFuture()
    cancelled_caught = [0]
    keep_going = [False]

    async def cancel_resistant_coro():
        while not fut.done():
            try:
                await core.AsyncFuture.shield(fut)
            except CancelledError as ex:
                cancelled_caught[0] += 1

    async def coro_main():
        await cancel_resistant_coro()

    task = core.PythonTask(coro_main(), 'coro_main')

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    assert not task.done()

    task_mgr.poll()
    assert not task.done()

    # No cancelling it once it started...
    for i in range(3):
        assert task.cancel()
        assert not task.done()

        for j in range(3):
            task_mgr.poll()
            assert not task.done()

    assert cancelled_caught[0] == 3

    fut.set_result(None)
    task_mgr.poll()
    assert task.done()
    assert not task.cancelled()


def test_coro_await_cancel_slow_task():
    # Cancel a coro that is awaiting a task that takes a few frames to respond
    # to its cancellation.  The outer coro should stay asleep until then.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_await_cancel_slow_task")

    fut = core.AsyncFuture()

    def inner_main():
        try:
            yield fut
        except CancelledError:
            yield
            yield
            raise

    async def outer_main():
        await inner

    inner = core.PythonTask(inner_main(), 'inner_main')
    inner.set_task_chain(task_chain.name)
    task_mgr.add(inner)

    outer = core.PythonTask(outer_main(), 'outer_main')
    outer.set_task_chain(task_chain.name)
    task_mgr.add(outer)

    task_chain.poll()
    assert inner.state == core.AsyncTask.S_awaiting
    assert outer.state == core.AsyncTask.S_awaiting

    assert outer.cancel()
    assert fut.cancelled()

    num_polls = 0
    while not inner.done():
        assert outer.state == core.AsyncTask.S_awaiting
        task_chain.poll()
        num_polls += 1
        assert num_polls < 10

    assert num_polls == 3
    task_chain.poll()
    assert inner.cancelled()
    assert outer.done()
    assert outer.cancelled()


def test_coro_cancel_before_return():
    # A coro that is cancelled while it is running, but returns normally
    # before the cancellation can be delivered, should still be cancelled.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_cancel_before_return")

    async def coro_main():
        assert task.cancel()
        return 42

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)
    task_chain.poll()

    assert task.done()
    assert task.cancelled()
    with pytest.raises(CancelledError):
        task.result()


def test_coro_await_unscheduled_task():
    # Awaiting a task that was never added to the task manager schedules it.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_await_unscheduled_task")

    async def inner_main():
        return 123

    async def outer_main():
        return await inner

    inner = core.PythonTask(inner_main(), 'inner_main')
    inner.set_task_chain(task_chain.name)
    assert not inner.is_alive()

    outer = core.PythonTask(outer_main(), 'outer_main')
    outer.set_task_chain(task_chain.name)
    task_mgr.add(outer)

    for i in range(3):
        task_chain.poll()

    assert inner.done()
    assert outer.done()
    assert outer.result() == 123


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
def test_coro_await_task_threaded():
    # Await tasks that are finishing in other threads at the same time.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_await_task_threaded")
    task_chain.set_num_threads(4)

    async def inner_main(i):
        return i

    async def outer_main(inner):
        return await inner

    outers = []
    try:
        for i in range(200):
            inner = core.PythonTask(inner_main(i), 'inner_main')
            inner.set_task_chain(task_chain.name)
            task_mgr.add(inner)

            outer = core.PythonTask(outer_main(inner), 'outer_main')
            outer.set_task_chain(task_chain.name)
            task_mgr.add(outer)
            outers.append(outer)

        task_chain.wait_for_tasks()
    finally:
        task_chain.stop_threads()

    for i, outer in enumerate(outers):
        assert outer.done()
        assert outer.result() == i


def test_coro_await_external():
    # Await an external future in a coro.
    fut = MockFuture()
    fut._result = 12345
    res = []

    async def coro_main():
        res.append(await fut)

    task = core.PythonTask(coro_main(), 'coro_main')

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    for i in range(5):
        task_mgr.poll()

    assert not task.done()
    fut._state = 'FINISHED'
    task_mgr.poll()
    assert task.done()
    assert not task.cancelled()
    assert res == [12345]


def test_coro_await_external_cancel_inner():
    # Cancel external future being awaited by a coro.
    fut = MockFuture()

    async def coro_main():
        await fut

    task = core.PythonTask(coro_main(), 'coro_main')

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    for i in range(5):
        task_mgr.poll()

    assert not task.done()
    fut._state = 'CANCELLED'
    assert not task.done()
    task_mgr.poll()
    assert task.done()
    assert task.cancelled()


def test_coro_await_external_cancel_outer():
    # Cancel task that is awaiting external future.
    fut = MockFuture()
    result = []

    async def coro_main():
        result.append(await fut)

    task = core.PythonTask(coro_main(), 'coro_main')

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    for i in range(5):
        task_mgr.poll()

    assert not task.done()
    fut._state = 'CANCELLED'
    assert not task.done()
    task_mgr.poll()
    assert task.done()
    assert task.cancelled()


def test_coro_exception():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_exception")

    def coro_main():
        raise RuntimeError
        yield None

    task = core.PythonTask(coro_main())
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)
    task_chain.wait_for_tasks()

    assert task.done()
    assert not task.cancelled()
    with pytest.raises(RuntimeError):
        task.result()


def test_future_result():
    # Cancelled
    fut = core.AsyncFuture()
    assert not fut.done()
    fut.cancel()
    with pytest.raises(CancelledError):
        fut.result()

    # None
    fut = core.AsyncFuture()
    fut.set_result(None)
    assert fut.done()
    assert fut.result() is None

    # Store int
    fut = core.AsyncFuture()
    fut.set_result(123)
    assert fut.result() == 123

    # Store string
    fut = core.AsyncFuture()
    fut.set_result("test\000\u1234")
    assert fut.result() == "test\000\u1234"

    # Store TypedWritableReferenceCount
    tex = core.Texture()
    rc = tex.get_ref_count()
    fut = core.AsyncFuture()
    fut.set_result(tex)
    assert tex.get_ref_count() == rc + 1
    assert fut.result() == tex
    assert tex.get_ref_count() == rc + 1
    assert fut.result() == tex
    assert tex.get_ref_count() == rc + 1
    fut = None
    assert tex.get_ref_count() == rc

    # Store EventParameter (no longer gets unwrapped)
    ep = core.EventParameter(0.5)
    fut = core.AsyncFuture()
    fut.set_result(ep)
    assert check_result(fut, ep)
    assert check_result(fut, ep)

    # Store TypedObject
    dg = core.Datagram(b"test")
    fut = core.AsyncFuture()
    fut.set_result(dg)
    assert check_result(fut, dg)
    assert check_result(fut, dg)

    # Store tuple
    fut = core.AsyncFuture()
    fut.set_result((1, 2))
    assert check_result(fut, (1, 2))

    # Store arbitrary Python object
    obj = object()
    rc = sys.getrefcount(obj)
    fut = core.AsyncFuture()
    fut.set_result(obj)
    assert sys.getrefcount(obj) == rc + 1
    assert fut.result() is obj
    assert sys.getrefcount(obj) == rc + 1
    assert fut.result() is obj
    assert sys.getrefcount(obj) == rc + 1
    fut = None
    assert sys.getrefcount(obj) == rc


def test_future_gather():
    fut1 = core.AsyncFuture()
    fut2 = core.AsyncFuture()

    # 0 and 1 arguments are special
    assert core.AsyncFuture.gather().done()
    assert core.AsyncFuture.gather(fut1) == fut1

    # Gathering not-done futures
    gather = core.AsyncFuture.gather(fut1, fut2)
    assert not gather.done()

    # One future done
    fut1.set_result(1)
    assert not gather.done()

    # Two futures done
    fut2.set_result(2)
    assert gather.done()

    assert not gather.cancelled()
    assert check_result(gather, [1, 2])


def test_future_gather_cancel_inner():
    fut1 = core.AsyncFuture()
    fut2 = core.AsyncFuture()

    # Gathering not-done futures
    gather = core.AsyncFuture.gather(fut1, fut2)
    assert not gather.done()

    # One future cancelled
    fut1.cancel()
    assert not gather.done()

    # Two futures cancelled
    fut2.set_result(2)
    assert gather.done()

    assert not gather.cancelled()
    with pytest.raises(CancelledError):
        assert gather.result()


def test_future_gather_cancel_outer():
    fut1 = core.AsyncFuture()
    fut2 = core.AsyncFuture()

    # Gathering not-done futures
    gather = core.AsyncFuture.gather(fut1, fut2)
    assert not gather.done()

    assert gather.cancel()
    assert gather.done()
    assert gather.cancelled()

    with pytest.raises(CancelledError):
        assert gather.result()


def test_future_shield():
    # An already done future is returned as-is (no cancellation can occur)
    inner = core.AsyncFuture()
    inner.set_result(None)
    outer = core.AsyncFuture.shield(inner)
    assert inner == outer

    # Normally finishing future
    inner = core.AsyncFuture()
    outer = core.AsyncFuture.shield(inner)
    assert not outer.done()
    inner.set_result(None)
    assert outer.done()
    assert not outer.cancelled()
    assert inner.result() is None

    # Normally finishing future with result
    inner = core.AsyncFuture()
    outer = core.AsyncFuture.shield(inner)
    assert not outer.done()
    inner.set_result(123)
    assert outer.done()
    assert not outer.cancelled()
    assert inner.result() == 123

    # Cancelled inner future does propagate cancellation outward
    inner = core.AsyncFuture()
    outer = core.AsyncFuture.shield(inner)
    assert not outer.done()
    inner.cancel()
    assert outer.done()
    assert outer.cancelled()

    # Finished outer future does nothing to inner
    inner = core.AsyncFuture()
    outer = core.AsyncFuture.shield(inner)
    outer.set_result(None)
    assert not inner.done()
    inner.cancel()
    assert not outer.cancelled()

    # Cancelled outer future does nothing to inner
    inner = core.AsyncFuture()
    outer = core.AsyncFuture.shield(inner)
    outer.cancel()
    assert not inner.done()
    inner.cancel()

    # Can be shielded multiple times
    inner = core.AsyncFuture()
    outer1 = core.AsyncFuture.shield(inner)
    outer2 = core.AsyncFuture.shield(inner)
    outer1.cancel()
    assert not inner.done()
    assert not outer2.done()
    inner.cancel()
    assert outer1.done()
    assert outer2.done()


def test_future_done_callback():
    fut = core.AsyncFuture()

    # Use the list hack since Python 2 doesn't have the "nonlocal" keyword.
    called = [False]
    def on_done(arg):
        assert arg == fut
        called[0] = True

    fut.add_done_callback(on_done)
    fut.cancel()
    assert fut.done()

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.poll()
    assert called[0]


def test_future_done_callback_already_done():
    # Same as above, but with the future already done when add_done_callback
    # is called.
    fut = core.AsyncFuture()
    fut.cancel()
    assert fut.done()

    # Use the list hack since Python 2 doesn't have the "nonlocal" keyword.
    called = [False]
    def on_done(arg):
        assert arg == fut
        called[0] = True

    fut.add_done_callback(on_done)

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.poll()
    assert called[0]


def test_event_future():
    queue = core.EventQueue()
    handler = core.EventHandler(queue)

    fut = handler.get_future("test")

    # If we ask again, we should get the same one.
    assert handler.get_future("test") == fut

    event = core.Event("test")
    handler.dispatch_event(event)

    assert fut.done()
    assert not fut.cancelled()
    assert fut.result() == event


def test_event_future_cancel():
    # This is a very strange thing to do, but it's possible, so let's make
    # sure it gives defined behavior.
    queue = core.EventQueue()
    handler = core.EventHandler(queue)

    fut = handler.get_future("test")
    fut.cancel()

    assert fut.done()
    assert fut.cancelled()

    event = core.Event("test")
    handler.dispatch_event(event)

    assert fut.done()
    assert fut.cancelled()


def test_event_future_cancel2():
    queue = core.EventQueue()
    handler = core.EventHandler(queue)

    # Make sure we get a new future if we cancelled the first one.
    fut = handler.get_future("test")
    fut.cancel()
    fut2 = handler.get_future("test")

    assert fut != fut2
    assert fut.done()
    assert fut.cancelled()
    assert not fut2.done()
    assert not fut2.cancelled()

def test_task_manager_cleanup_non_panda_future():
    future = MockFuture()
    # Create a weakref so we can verify the future was cleaned up.
    future_ref = weakref.ref(future)

    async def coro_main():
        return await future

    task = core.PythonTask(coro_main(), 'coro_main')
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    # Poll the task_mgr so the PythonTask starts polling on future.done()
    task_mgr.poll()
    future._result = 'Done123'
    future._state = 'DONE'
    # Drop our reference to the future, `task` should hold the only reference
    del future
    # Recognize the future has completed
    task_mgr.poll()

    # Verify the task was completed.
    assert task.result() == 'Done123'
    del coro_main # this should break the last strong reference to the mock future

    assert future_ref() is None, "MockFuture was not cleaned up!"

def test_await_future_result_cleanup():
    # Create a simple future and an object for it to return
    future = core.AsyncFuture()

    class TestObject:
        pass

    test_result = TestObject()
    future_result_ref = weakref.ref(test_result)

    # Setup an async environment and dispatch it to a task chain to await the future
    async def coro_main():
        nonlocal test_result
        future.set_result(test_result)
        del test_result
        await future

    task = core.PythonTask(coro_main(), 'coro_main')
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_mgr.add(task)
    # Poll the task_mgr so the PythonTask starts polling on future.done()
    task_mgr.poll()
    # Break all possible references to the future object
    del task
    del coro_main
    del future # this should break the last strong reference to the future

    assert future_result_ref() is None, "TestObject was not cleaned up!"


def test_coro_cancel_then_await():
    # A coro that is cancelled while it is running gets the CancelledError at
    # the next await, and the future it tried to wait on is cancelled.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_cancel_then_await")

    fut = core.AsyncFuture()
    caught = []

    async def coro_main():
        assert task.cancel()
        try:
            await fut
        except CancelledError:
            caught.append(True)
            raise

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    for i in range(3):
        task_chain.poll()

    assert caught == [True]
    assert fut.cancelled()
    assert task.done()
    assert task.cancelled()


def test_coro_cancel_passed_on_once():
    # Every call to cancel() is passed on to the awaited future exactly once,
    # whether the task was already waiting on it or not.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_cancel_passed_on_once")

    class ResistantFuture(core.AsyncFuture):
        num_cancels = 0

        def cancel(self):
            self.num_cancels += 1
            return False

    fut = ResistantFuture()

    async def coro_main():
        assert task.cancel()
        try:
            await fut
        except CancelledError:
            pass
        return 42

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    # Cancelled before it started waiting.
    for i in range(3):
        task_chain.poll()
    assert fut.num_cancels == 1
    assert task.state == core.AsyncTask.S_awaiting

    # Cancelled while it was waiting.
    assert task.cancel()
    assert fut.num_cancels == 2
    for i in range(3):
        task_chain.poll()
    assert fut.num_cancels == 2
    assert task.state == core.AsyncTask.S_awaiting

    # The future ignored it both times, so the task gets the CancelledError
    # only once the future is done.
    fut.set_result(None)
    for i in range(3):
        task_chain.poll()
    assert fut.num_cancels == 2
    assert task.done()
    assert not task.cancelled()
    assert task.result() == 42


def test_task_stale_wake():
    # A task that died while it was on a future's list of waiting tasks, and
    # that was added again afterwards, should not be bothered when that
    # future is eventually done.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_stale_wake")

    fut1 = core.AsyncFuture()
    fut2 = core.AsyncFuture()
    steps = []

    def task_main(task):
        assert task.remove()
        yield fut1
        steps.append('resumed')
        yield fut2
        steps.append('fut2')
        return task.done

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    task_chain.poll()
    assert not task.is_alive()
    assert not steps

    # Adding it back makes it pick up where it left off, and wait on fut2.
    task_mgr.add(task)
    for i in range(3):
        task_chain.poll()
    assert steps == ['resumed']
    assert task.state == core.AsyncTask.S_awaiting

    # It is no longer waiting on this one.
    fut1.set_result(None)
    for i in range(3):
        task_chain.poll()
    assert steps == ['resumed']
    assert task.state == core.AsyncTask.S_awaiting

    fut2.set_result(None)
    for i in range(3):
        task_chain.poll()
    assert steps == ['resumed', 'fut2']
    assert not task.is_alive()


def test_coro_remove_then_future_done():
    # A coro that was removed should not be brought back to life by a future
    # that it had been waiting on.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_remove_then_future_done")

    fut = core.AsyncFuture()
    resumed = []

    async def coro_main():
        assert task.remove()
        await fut
        resumed.append(True)

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    task_chain.poll()
    assert not task.is_alive()
    assert task.cancelled()

    fut.set_result(None)
    for i in range(3):
        task_chain.poll()

    assert not resumed
    assert not task.is_alive()
    assert task.get_manager() is None


def test_coro_await_self():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_await_self")

    async def coro_main():
        with pytest.raises(RuntimeError):
            await task
        return 42

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    for i in range(3):
        task_chain.poll()

    assert task.done()
    assert task.result() == 42


def test_coro_yield_self():
    # Same as above, but with a generator that yields the task directly.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_yield_self")

    def coro_main():
        with pytest.raises(RuntimeError):
            yield task
        # It should still be able to yield other things afterwards.
        yield
        return 42

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    for i in range(3):
        task_chain.poll()

    assert task.done()
    assert task.result() == 42


def test_coro_yield_self_uncaught():
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_yield_self_uncaught")

    def coro_main():
        yield task

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    for i in range(3):
        task_chain.poll()

    assert task.done()
    assert not task.cancelled()
    with pytest.raises(RuntimeError):
        task.result()


def test_coro_await_in_sequence():
    # A coro that is part of a sequence can't be woken up by a future, but it
    # should still get there.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_coro_await_in_sequence")

    fut = core.AsyncFuture()
    steps = []

    async def coro_main():
        steps.append('before')
        assert await fut == 'result'
        steps.append('after')

    def task_main(task):
        steps.append('next')
        return task.done

    seq = core.AsyncTaskSequence('seq')
    seq.add_task(core.PythonTask(coro_main(), 'coro_main'))
    seq.add_task(core.PythonTask(task_main, 'task_main'))
    seq.set_task_chain(task_chain.name)
    task_mgr.add(seq)

    for i in range(3):
        task_chain.poll()
    assert steps == ['before']
    assert seq.is_alive()

    fut.set_result('result')
    for i in range(5):
        task_chain.poll()

    assert steps == ['before', 'after', 'next']
    assert seq.done()
    assert not seq.cancelled()


def test_task_cancel_then_block():
    # A task that was cancelled while running may still block on a future
    # afterwards, and that future is not cancelled on its account.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_then_block")

    fut = core.AsyncFuture()
    done_fut = core.AsyncFuture()
    done_fut.set_result('done')
    results = []

    def task_main(task):
        assert task.cancel()
        results.append(done_fut.result())
        with pytest.raises(TimeoutError):
            fut.result(0.001)
        results.append('timeout')
        return task.cont

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)
    task_chain.poll()

    assert results == ['done', 'timeout']
    assert not fut.done()
    assert task.done()
    assert task.cancelled()


def test_task_cancel_then_readd():
    # A task that is cancelled while running, but that is added back before it
    # returns, should not still be considered cancelled the next time it runs.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_then_readd")

    fut = core.AsyncFuture()
    runs = []

    def task_main(task):
        runs.append(len(runs))
        if len(runs) == 1:
            assert task.cancel()
            task_mgr.add(task)
        elif len(runs) == 3:
            with pytest.raises(TimeoutError):
                fut.result(0.001)
        return task.cont

    task = core.PythonTask(task_main, 'task_main')
    task.set_task_chain(task_chain.name)
    task_mgr.add(task)

    for i in range(5):
        task_chain.poll()

    assert len(runs) == 5
    assert not fut.done()
    assert task.is_alive()
    task.remove()


def test_task_rename_upon_birth_death():
    # Renaming a task is allowed at any time, including when it is not (yet,
    # or any longer) on the name index of the task manager.
    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_rename_upon_birth_death")

    class Owner:
        def _addTask(self, task):
            assert task_mgr.find_task('rename_initial') is None
            task.name = 'rename_born'

        def _clearTask(self, task):
            pass

    def upon_death(task):
        assert task_mgr.find_task('rename_born') is None
        task.name = 'rename_dead'

    def task_main(task):
        assert task_mgr.find_task('rename_born') == task
        return task.done

    task = core.PythonTask(task_main, 'rename_initial')
    task.set_task_chain(task_chain.name)
    task.set_owner(Owner())
    task.set_upon_death(upon_death)
    task_mgr.add(task)

    assert task.name == 'rename_born'
    assert task_mgr.find_task('rename_initial') is None
    assert task_mgr.find_task('rename_born') == task

    task_chain.poll()

    assert task.done()
    assert task.name == 'rename_dead'
    assert task_mgr.find_task('rename_born') is None
    assert task_mgr.find_task('rename_dead') is None


def test_task_manager_cleanup_awaiting():
    # Cleaning up the task manager should also get rid of tasks that are
    # waiting on a future, and they should stay gone when it is done.
    task_mgr = core.AsyncTaskManager("test_task_manager_cleanup_awaiting")

    fut = core.AsyncFuture()
    resumed = []

    async def inner_main():
        await fut
        resumed.append('inner')

    async def outer_main():
        await inner
        resumed.append('outer')

    async def polling_main():
        await MockFuture()
        resumed.append('polling')

    inner = core.PythonTask(inner_main(), 'inner_main')
    outer = core.PythonTask(outer_main(), 'outer_main')
    polling = core.PythonTask(polling_main(), 'polling_main')
    task_mgr.add(inner)
    task_mgr.add(outer)
    task_mgr.add(polling)

    task_mgr.poll()
    assert inner.state == core.AsyncTask.S_awaiting
    assert outer.state == core.AsyncTask.S_awaiting
    assert polling.state == core.AsyncTask.S_active
    assert task_mgr.get_num_tasks() == 3

    task_mgr.cleanup()

    assert task_mgr.get_num_tasks() == 0
    for task in (inner, outer, polling):
        assert not task.is_alive()
        assert task.get_manager() is None
        assert task.done()
        assert task.cancelled()

    # The future completing should not have any effect on them now.
    fut.set_result(None)
    task_mgr.poll()

    assert not resumed
    for task in (inner, outer, polling):
        assert not task.is_alive()
        assert task.get_manager() is None


def test_task_manager_cleanup_done_callback():
    # If a task is cancelled by cleanup(), its done callbacks belong to the same
    # task manager, so they are cancelled as well.  In particular, they should
    # not be scheduled on the global task manager instead.
    task_mgr = core.AsyncTaskManager("test_task_manager_cleanup_done_callback")
    global_mgr = core.AsyncTaskManager.get_global_ptr()

    async def coro_main():
        await core.AsyncFuture()

    task = core.PythonTask(coro_main(), 'coro_main')
    task_mgr.add(task)
    task_mgr.poll()

    calls = []
    task.add_done_callback(calls.append)

    num_global_tasks = global_mgr.get_num_tasks()
    task_mgr.cleanup()
    assert task.cancelled()
    assert task_mgr.get_num_tasks() == 0
    assert global_mgr.get_num_tasks() == num_global_tasks

    task_mgr.poll()
    global_mgr.poll()
    assert not calls


@pytest.mark.skipif(not core.Thread.is_threading_supported(),
                    reason="Threading support disabled")
@pytest.mark.parametrize('blocking', (False, True))
def test_task_cancel_threaded(blocking):
    # Cancel tasks from other threads at the same time as the futures that
    # they are waiting on are being completed.  Every task should end up done
    # one way or the other, with none left waiting forever.
    import random
    import threading

    task_mgr = core.AsyncTaskManager.get_global_ptr()
    task_chain = task_mgr.make_task_chain("test_task_cancel_threaded")
    task_chain.set_num_threads(4)

    rng = random.Random(blocking)
    tasks = []
    futs = []

    async def coro_main(futs, catch):
        for fut in futs:
            try:
                await fut
            except CancelledError:
                if not catch:
                    raise
        return 'done'

    def task_main(futs, task):
        for fut in futs:
            fut.result()
        return task.done

    try:
        for i in range(100):
            task_futs = [core.AsyncFuture() for j in range(3)]
            futs.extend(task_futs)
            if blocking:
                task = core.PythonTask(task_main, 'task_main')
                task.set_args((task_futs,), True)
            else:
                catch = (rng.random() < 0.3)
                task = core.PythonTask(coro_main(task_futs, catch), 'coro_main')
            task.set_task_chain(task_chain.name)
            task_mgr.add(task)
            tasks.append(task)

        def complete(futs):
            for fut in futs:
                if not fut.done():
                    fut.set_result(None)
                time.sleep(0)

        def cancel(tasks):
            for task in tasks:
                task.cancel()
                time.sleep(0)

        threads = []
        threads.append(threading.Thread(target=complete, args=(rng.sample(futs, len(futs)),)))
        for i in range(2):
            threads.append(threading.Thread(target=cancel, args=(rng.sample(tasks, len(tasks) // 2),)))

        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()

        for task in tasks:
            task.wait(10.0)

        assert [task for task in tasks if not task.done()] == []
        for fut in futs:
            assert fut.done()
            if blocking:
                # Only awaiting a future passes on the cancellation.
                assert not fut.cancelled()

    finally:
        for fut in futs:
            if not fut.done():
                fut.cancel()
        task_chain.stop_threads()


@pytest.mark.parametrize('how', ('task', 'manager', 'collection', 'name'))
def test_task_remove_awaiting(how):
    # A task that is waiting on a future is not on any of the run queues, but
    # it should still be possible to find it and to remove it.
    task_mgr = core.AsyncTaskManager("test_task_remove_awaiting")

    fut = core.AsyncFuture()
    resumed = []
    deaths = []

    async def coro_main():
        try:
            await fut
        finally:
            resumed.append(True)

    task = core.PythonTask(coro_main(), 'coro_main')
    task.set_upon_death(lambda task: deaths.append(task))
    task_mgr.add(task)
    task_mgr.poll()
    assert task.state == core.AsyncTask.S_awaiting
    assert task.is_alive()

    # It is listed, though it counts as neither active nor sleeping.
    assert task_mgr.has_task(task)
    assert task_mgr.get_num_tasks() == 1
    assert list(task_mgr.get_tasks()) == [task]
    assert list(task_mgr.find_task_chain('default').get_tasks()) == [task]
    assert list(task_mgr.get_active_tasks()) == []
    assert list(task_mgr.get_sleeping_tasks()) == []

    stream = core.StringStream()
    task_mgr.write(stream)
    assert b'coro_main' in stream.data

    if how == 'task':
        assert task.remove()
    elif how == 'manager':
        assert task_mgr.remove(task)
    elif how == 'collection':
        assert task_mgr.remove(task_mgr.get_tasks()) == 1
    elif how == 'name':
        assert task_mgr.remove(task_mgr.find_tasks('coro_main')) == 1

    assert task.state == core.AsyncTask.S_inactive
    assert not task.is_alive()
    assert task.done()
    assert task.cancelled()
    assert deaths == [task]
    assert not task_mgr.has_task(task)
    assert task_mgr.get_num_tasks() == 0
    assert list(task_mgr.get_tasks()) == []
    assert task_mgr.find_task('coro_main') is None

    # There is nothing left to remove.
    assert not task.remove()

    # The future is left alone, and no longer wakes up the task.
    assert not fut.done()
    assert not resumed
    fut.set_result(None)
    for i in range(3):
        task_mgr.poll()
    assert not resumed
    assert not task.is_alive()
    assert deaths == [task]
    assert task_mgr.get_num_tasks() == 0
