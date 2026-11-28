"""The runtime's polls wait until something happens, without loading firmware libraries.

A poll takes the wake-up descriptor, makes a pass, and finding nothing waits on the wake-up
descriptor and the buses until the runtime next has work due, then makes one more pass. Each way
work arrives must end the wait promptly: an event or an input queued on another thread, a firmware
callback finishing with updates queued behind it, the bus, a translation change. Deadlines (a message's timeout, retired
objects to free, sd-bus's own timeout) bound it. 0 never waits; -1 waits until one of them.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <thread>
using C = BrtRuntime::Container;
using K = BrtRuntime::ContainerKind;
using Ms = std::chrono::milliseconds;
static int bus_fd = -1;
static uint64_t bus_due = UINT64_MAX;
static bool dispatch(void *) { return false; }
static void poll_data(BrtRuntime::PollData *out, const void *) { *out = {bus_fd, POLLIN, bus_due}; }
static long long since(BrtRuntime::Clock::time_point start) {
    return std::chrono::duration_cast<Ms>(BrtRuntime::Clock::now() - start).count();
}
static uint64_t monotonic_usec_in(int ms) {
    timespec now{}; clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000 + static_cast<uint64_t>(ms) * 1000;
}
int main() {
    BrtRuntime rt;
    rt.running = rt.focused = true;
    rt.dispatch = dispatch;
    rt.poll_data = poll_data;
    rt.connection = Connection(reinterpret_cast<NativeConnection*>(new int(0)));   // never dereferenced
    rt.wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(rt.wake_fd >= 0);
    BrtEvent event{};
    BrtInput input{};
    pollfd fds[3]; int timeout = 0;

    // Nothing to do: 0 returns at once, a timeout is waited out, -1 is valid and below it is not.
    auto start = BrtRuntime::Clock::now();
    assert(brt_poll_event(&rt, 0, &event) == 0 && since(start) < 50);
    start = BrtRuntime::Clock::now();
    assert(brt_poll_event(&rt, 120, &event) == 0 && since(start) >= 110);
    assert(brt_poll_event(&rt, -2, &event) == -1);
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && fds[0].fd == rt.wake_fd && timeout == -1);

    // An event from another thread ends a -1 wait, and is what the second pass returns.
    start = BrtRuntime::Clock::now();
    std::thread later([&] { std::this_thread::sleep_for(Ms(80)); rt.report({BRT_EVENT_ACTIVATED, 0, 7, 0}); });
    assert(brt_poll_event(&rt, -1, &event) == 1 && event.row == 7);
    later.join();
    assert(since(start) >= 70 && since(start) < 1000);

    // Queued before the poll: no wait. brt_poll_fds says there is something to take.
    rt.report({BRT_EVENT_ACTIVATED, 0, 8, 0});
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == 0);
    start = BrtRuntime::Clock::now();
    assert(brt_poll_event(&rt, -1, &event) == 1 && event.row == 8 && since(start) < 50);

    // brt_poll_input stops waiting for an event, which is its caller's to take next.
    start = BrtRuntime::Clock::now();
    std::thread event_later([&] { std::this_thread::sleep_for(Ms(60)); rt.report({BRT_EVENT_ACTIVATED, 0, 9, 0}); });
    assert(brt_poll_input(&rt, -1, &input) == 0);
    event_later.join();
    assert(since(start) < 1000);
    assert(brt_poll_event(&rt, 0, &event) == 1 && event.row == 9);

    // A key on the key thread (a surface's input) ends brt_poll_input's wait.
    rt.surface = rt.surface_current = true;
    rt.surface_flags = BRT_RAW_TERMINAL;
    uint32_t key[5] = {1, 1, 0, 'a', 1};
    start = BrtRuntime::Clock::now();
    std::thread typed([&] { std::this_thread::sleep_for(Ms(60)); assert(rt.surface_key(key, rt.surface_flags)); });
    assert(brt_poll_input(&rt, -1, &input) == 1);
    typed.join();
    assert(since(start) < 1000);

    // An event reported inside a firmware callback wakes the app only when the outermost one finishes,
    // as the firmware refuses its speech and sounds until then.
    rt.take_wake();
    rt.native_depth = 2;                                                  // nested callbacks
    rt.report({BRT_EVENT_ACTIVATED, 0, 10, 0});
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == -1);
    { pollfd wake{rt.wake_fd, POLLIN, 0}; assert(poll(&wake, 1, 0) == 0); }
    rt.finish_native();                                                   // the inner one: not yet
    { pollfd wake{rt.wake_fd, POLLIN, 0}; assert(poll(&wake, 1, 0) == 0); }
    rt.finish_native();
    { pollfd wake{rt.wake_fd, POLLIN, 0}; assert(poll(&wake, 1, 0) == 1); }
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == 0);
    assert(brt_poll_event(&rt, -1, &event) == 1 && event.row == 10);

    // An update queued behind a firmware callback is applied when the callback finishes, which
    // wakes the wait; brt_poll_fds leaves it to that wake-up meanwhile.
    bool applied = false;
    rt.native_depth = 1;
    assert(rt.enqueue([&] { applied = true; }) == 1);
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == -1);
    start = BrtRuntime::Clock::now();
    std::thread callback([&] { std::this_thread::sleep_for(Ms(60)); rt.finish_native(); });
    assert(brt_poll_event(&rt, -1, &event) == 0 && applied);
    callback.join();
    assert(since(start) >= 50 && since(start) < 1000);
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == -1);

    // Deadlines bound the wait: a message's timeout, retired objects (only while one of the
    // app's own screens is current), sd-bus's own.
    auto message = std::make_shared<C>();
    message->serial = 99; message->id = 40; message->kind = K::Message;
    message->native = Shared(new int(0), [](void *p) { delete static_cast<int*>(p); });
    message->deadline = BrtRuntime::Clock::now() + Ms(200);
    rt.nodes.push_back(message);
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout > 150 && timeout <= 200);
    message->deadline = BrtRuntime::Clock::time_point{};
    rt.retired.emplace_back(Shared(new int(0), [](void *p) { delete static_cast<int*>(p); }),
                            BrtRuntime::Clock::now() - std::chrono::seconds(11) + Ms(100));
    static int firmware_screen;
    rt.current = &firmware_screen;
    rt.root_current = false;
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout == -1);   // a firmware screen is current
    rt.running = false;
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == -1);                    // and polls need a running runtime
    rt.running = true;
    auto ours = std::make_shared<C>();
    ours->serial = 98; ours->id = 41; ours->kind = K::List;
    ours->native = Shared(new int(0), [](void *p) { delete static_cast<int*>(p); });
    rt.nodes.push_back(ours);
    rt.current = ours->native.get();
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 1 && timeout > 50 && timeout <= 100);
    rt.retired.clear();

    // A translation change the firmware handled during the pass ends the wait, as a state change
    // the app may watch for (bread_app_translation_revision).
    static uint32_t revision = 4;
    rt.translation_revision = &revision; rt.pumped_revision = 4;
    start = BrtRuntime::Clock::now();
    assert(brt_poll_event(&rt, 300, &event) == 0 && since(start) >= 250);  // unchanged: waited out
    revision = 5;
    start = BrtRuntime::Clock::now();
    assert(brt_poll_event(&rt, -1, &event) == 0 && since(start) < 50);
    rt.translation_revision = nullptr;

    int pipe_fds[2]; assert(pipe(pipe_fds) == 0);
    bus_fd = pipe_fds[0]; bus_due = monotonic_usec_in(150);
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 2 && fds[1].fd == bus_fd && fds[1].events == POLLIN);
    assert(timeout > 100 && timeout <= 150);
    bus_due = 0;                                                           // a pass is due now
    assert(brt_poll_fds(&rt, fds, 3, &timeout) == 2 && timeout == 0);
    bus_due = UINT64_MAX;
    // The bus becoming readable ends the wait.
    start = BrtRuntime::Clock::now();
    std::thread message_in([&] { std::this_thread::sleep_for(Ms(60)); assert(write(pipe_fds[1], "x", 1) == 1); });
    assert(brt_poll_event(&rt, -1, &event) == 0);
    message_in.join();
    assert(since(start) >= 50 && since(start) < 1000);
    assert(brt_poll_fds(&rt, fds, 1, &timeout) == 1);                     // CAP is kept to
    rt.nodes.clear();
    rt.connection.release();
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativePoll(unittest.TestCase):
    def test_polls_wait_until_something_happens(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'poll.cpp'
            binary = Path(temporary) / 'poll'
            source.write_text(SOURCE)
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
