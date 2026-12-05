"""Exercise CPU busy-spin configuration/lifecycle against a real Linux seekdb."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import threading
import time

import pymysql


def eventually(description, predicate, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError(description)


def spin_threads(pid):
    result = {}
    for task in Path(f'/proc/{pid}/task').glob('*'):
        try:
            if task.joinpath('comm').read_text().strip() == 'CpuBusySpin':
                fields = task.joinpath('stat').read_text().rsplit(')', 1)[1].split()
                result[task.name] = int(fields[11]) + int(fields[12])
        except FileNotFoundError:
            pass
    return result


def spin_cpu(pid, seconds=1):
    before = spin_threads(pid)
    started = time.monotonic()
    time.sleep(seconds)
    after = spin_threads(pid)
    return sum(after[t] - ticks for t, ticks in before.items() if t in after) / (
        os.sysconf('SC_CLK_TCK') * (time.monotonic() - started))


@contextmanager
def traffic(dsn, clients=8):
    stop = threading.Event()
    completed = [0] * clients

    def client(index):
        with pymysql.connect(**dsn) as connection:
            with connection.cursor() as cursor:
                while not stop.is_set():
                    cursor.execute('SELECT 1')
                    assert cursor.fetchone() == (1,)
                    completed[index] += 1

    with ThreadPoolExecutor(max_workers=clients) as pool:
        jobs = [pool.submit(client, index) for index in range(clients)]
        try:
            yield completed
        finally:
            stop.set()
            for job in jobs:
                job.result(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--port', type=int, default=2897)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    cpus = sorted(os.sched_getaffinity(0))[:2]
    dsn = dict(host='127.0.0.1', port=args.port, user='root',
               connect_timeout=2, read_timeout=5, write_timeout=5, autocommit=True)
    measurements = {}
    with tempfile.TemporaryDirectory(prefix='cpu-spin-instance-') as base:
        with (args.output/'seekdb.log').open('w') as log:
            process = subprocess.Popen([
                'taskset', '-c', ','.join(map(str, cpus)), str(args.binary.resolve()),
                '--nodaemon', f'--base-dir={base}', f'--port={args.port}',
            ], stdout=log, stderr=subprocess.STDOUT)
            try:
                def ready():
                    if process.poll() is not None:
                        raise RuntimeError(f'seekdb exited {process.returncode}; see {log.name}')
                    try:
                        with pymysql.connect(**dsn) as connection:
                            with connection.cursor() as cursor:
                                cursor.execute('SELECT 1')
                                return cursor.fetchone() == (1,)
                    except pymysql.OperationalError:
                        return False

                eventually('SQL startup', ready, 300)
                with pymysql.connect(**dsn) as connection:
                    with connection.cursor() as cursor:
                        def configure(name, value):
                            cursor.execute(f"ALTER SYSTEM SET {name}='{value}'")

                        configure('_cpu_busy_spin_threads', 0)
                        for invalid in (-2, 257):
                            try:
                                configure('_cpu_busy_spin_threads', invalid)
                            except pymysql.MySQLError:
                                pass
                            else:
                                raise AssertionError(f'accepted invalid thread count {invalid}')
                        configure('_cpu_busy_spin_threads', -1)
                        configure('_cpu_busy_spin_min_requests', 100)
                        configure('_cpu_busy_spin_min_sessions', 4)
                        configure('_cpu_busy_spin_idle_time', '100ms')
                        time.sleep(0.5)
                        assert not spin_threads(process.pid), 'idle startup created spin threads'
                        # A busy serial client plus this control connection is
                        # below the session threshold despite high request rate.
                        with traffic(dsn, clients=1) as completed:
                            eventually('serial client produces requests', lambda: completed[0] >= 200)
                            count_before, started = completed[0], time.monotonic()
                            time.sleep(1)
                            measurements['low_session_qps'] = (completed[0] - count_before) / (
                                time.monotonic() - started)
                            assert measurements['low_session_qps'] > 100, measurements
                            assert not spin_threads(process.pid), 'serial traffic activated spinning'

                            configure('_cpu_busy_spin_min_sessions', 0)
                            eventually('zero session threshold restores rate-only activation',
                                       lambda: len(spin_threads(process.pid)) == 2 * len(cpus))
                            eventually('rate-only activation consumes CPU',
                                       lambda: spin_cpu(process.pid, 0.4) > 0.2)
                            configure('_cpu_busy_spin_min_sessions', 4)
                            eventually('low sessions stop deadline renewal',
                                       lambda: spin_cpu(process.pid, 0.3) < 0.1)
                            measurements['low_session_cpu_cores'] = spin_cpu(process.pid)
                            assert measurements['low_session_cpu_cores'] < 0.1, measurements
                            configure('_cpu_busy_spin_threads', 0)
                            eventually('reset serial probe workers', lambda: not spin_threads(process.pid))
                        configure('_cpu_busy_spin_threads', -1)
                        with traffic(dsn):
                            eventually('automatic affinity-aware thread count',
                                       lambda: len(spin_threads(process.pid)) == 2 * len(cpus))
                            measurements['active_cpu_cores'] = spin_cpu(process.pid)
                            assert measurements['active_cpu_cores'] > 0.2, measurements
                            configure('_cpu_busy_spin_threads', 1)
                            eventually('dynamic resize', lambda: len(spin_threads(process.pid)) == 1)
                        time.sleep(0.5)
                        measurements['idle_cpu_cores'] = spin_cpu(process.pid)
                        assert measurements['idle_cpu_cores'] < 0.1, measurements
                        with traffic(dsn, clients=1) as completed:
                            # Disconnect accounting is asynchronous. Allow the
                            # old concurrent sessions to retire before checking
                            # that sustained serial traffic cannot renew spinning.
                            def serial_has_stopped_spinning():
                                count_before, started = completed[0], time.monotonic()
                                measurements['post_concurrency_serial_cpu_cores'] = spin_cpu(process.pid)
                                measurements['post_concurrency_serial_qps'] = (completed[0] - count_before) / (
                                    time.monotonic() - started)
                                return (measurements['post_concurrency_serial_cpu_cores'] < 0.1
                                        and measurements['post_concurrency_serial_qps'] > 100)

                            eventually('retired sessions cease renewing spinning',
                                       serial_has_stopped_spinning)
                        with traffic(dsn):
                            eventually('traffic reactivates spinning', lambda: spin_cpu(process.pid, 0.4) > 0.2)
                            disable_started = time.monotonic()
                            configure('_cpu_busy_spin_threads', 0)
                            eventually('disable reclaims threads', lambda: not spin_threads(process.pid), 2)
                            measurements['disable_reclaim_seconds'] = time.monotonic() - disable_started
                            time.sleep(0.5)
                            assert not spin_threads(process.pid), 'disabled service recreated threads'
                        configure('_cpu_busy_spin_threads', 2)
                        configure('_cpu_busy_spin_idle_time', '10s')
                        with traffic(dsn):
                            eventually('reactivation after disable', lambda: len(spin_threads(process.pid)) == 2)
                # Stop while the 10-second busy deadline is still live.
                stopped = time.monotonic()
                # seekdb reserves SIGUSR1 for graceful shutdown; SIGTERM is an
                # intentional immediate SIGKILL in ObSignalHandle.
                process.send_signal(signal.SIGUSR1)
                # prepare_stop() deliberately reserves five seconds before
                # initiating runtime shutdown; include that existing grace.
                eventually('shutdown reclaims spin workers', lambda: not spin_threads(process.pid), 15)
                measurements['spin_reclaim_seconds'] = time.monotonic() - stopped
                process.wait(timeout=30)
                measurements['shutdown_seconds'] = time.monotonic() - stopped
                assert process.returncode == 0, process.returncode
                measurements['passed'] = True
                (args.output/'result.json').write_text(json.dumps(measurements, indent=2) + '\n')
                print(json.dumps(measurements, indent=2), flush=True)
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                if Path(base, 'log').exists():
                    shutil.copytree(Path(base, 'log'), args.output/'server-logs', dirs_exist_ok=True)


if __name__ == '__main__':
    main()
