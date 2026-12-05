"""Compare SET behavior on disposable seekdb instances; optionally time setup.

Run once against the baseline, then against the candidate with --compare.
The caller owns instance startup/shutdown. This script temporarily changes
global password settings and creates a unique, unprivileged test account.
"""
import argparse
from collections import Counter
import json
import math
import os
from pathlib import Path
import statistics
import time
import uuid

import pymysql


# Keep these statements equal to the official adapter's connection setup.
SESSION_SETUP = (
    "SET SESSION time_zone='+00:00'",
    "SET SESSION sql_mode='STRICT_ALL_TABLES'",
    'SET SESSION ob_query_timeout=30000000',
    'SET SESSION ob_trx_timeout=1800000000',
    'SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ',
)
PASSWORD_VARS = (
    'validate_password_length', 'validate_password_mixed_case_count',
    'validate_password_number_count', 'validate_password_special_char_count',
)
SEED = (8, 1, 1, 1)
TRANSPORT_ERRORS = {2002, 2003, 2006, 2013, 2055}


def sql(connection, statement, args=()):
    with connection.cursor() as cursor:
        cursor.execute(statement, args)
        return [list(row) for row in cursor.fetchall()] if cursor.description else []


def password_state(connection):
    rows = sql(connection, 'SELECT ' + ','.join('@@GLOBAL.' + v for v in PASSWORD_VARS))
    return tuple(int(value) for value in rows[0])


def wait_password(connection, expected):
    deadline = time.monotonic() + 5
    while True:
        actual = password_state(connection)
        if actual == expected:
            return list(actual)
        if time.monotonic() >= deadline:
            raise AssertionError(f'password settings {actual}, expected {expected}')
        time.sleep(0.05)


def set_password_state(connection, values):
    # Set length last, after the component counts, to preserve cascade semantics.
    sql(connection, 'SET ' + ', '.join(
        f'GLOBAL {PASSWORD_VARS[i]}={int(values[i])}' for i in (1, 2, 3, 0)))
    wait_password(connection, values)


def run_case(connection, cases, name, statement, *, expect_error=False,
             check=None, expected_rows=None, expected_password=None):
    outcome = {'name': name}
    try:
        outcome['rows'] = sql(connection, statement)
        outcome['error_code'] = None
    except pymysql.MySQLError as error:
        code = error.args[0] if error.args else 0
        if not isinstance(code, int) or code <= 0 or code in TRANSPORT_ERRORS:
            raise
        outcome['rows'] = []
        outcome['error_code'] = code
    # Error messages can contain account/server identities. Preserve SQL error
    # codes and warning levels/codes, not those environment-dependent strings.
    outcome['warnings'] = [row[:2] for row in sql(connection, 'SHOW WARNINGS')]
    cases.append(outcome)
    assert (outcome['error_code'] is not None) == expect_error, outcome
    if check:
        outcome['observed'] = sql(connection, check)
        if expected_rows is not None:
            assert outcome['observed'] == expected_rows, outcome
    if expected_password is not None:
        outcome['password_state'] = wait_password(connection, expected_password)
    return outcome


def regression(dsn, result):
    cases = result['behavior']['cases']
    username = 'set_init_' + uuid.uuid4().hex[:12]
    # This credential belongs only to the temporary account, never to root.
    test_password = 'SetInit_Probe_42!'
    created = False
    with pymysql.connect(**dsn) as connection:
        original = password_state(connection)
        try:
            set_password_state(connection, (0, 0, 0, 0))
            sql(connection, 'CREATE USER %s@%s IDENTIFIED BY %s',
                (username, '%', test_password))
            created = True
            set_password_state(connection, SEED)
            for i, statement in enumerate(SESSION_SETUP):
                run_case(connection, cases, f'official_session_setup_{i + 1}', statement)
            run_case(connection, cases, 'official_session_values', 'DO 1', check=(
                'SELECT @@session.time_zone, @@session.sql_mode, '
                '@@session.ob_query_timeout, @@session.ob_trx_timeout, @@session.tx_isolation'),
                expected_rows=[['+00:00', 'STRICT_ALL_TABLES', 30000000, 1800000000,
                                'REPEATABLE-READ']], expected_password=SEED)
            run_case(connection, cases, 'ordinary_and_user_variables',
                "SET SESSION time_zone='+01:00', @set_init_a=41, @set_init_b=@set_init_a+1",
                check='SELECT @@session.time_zone, @set_init_a, @set_init_b',
                expected_rows=[['+01:00', 41, 42]], expected_password=SEED)
            run_case(connection, cases, 'subquery_value', 'SET @set_init_sub=(SELECT 7)',
                check='SELECT @set_init_sub', expected_rows=[[7]], expected_password=SEED)
            run_case(connection, cases, 'session_default', 'SET SESSION ob_query_timeout=DEFAULT',
                check='SELECT @@session.ob_query_timeout=@@global.ob_query_timeout',
                expected_rows=[[1]], expected_password=SEED)
            run_case(connection, cases, 'unknown_variable',
                'SET SESSION set_init_nonexistent_variable=1', expect_error=True,
                expected_password=SEED)
            run_case(connection, cases, 'invalid_timezone',
                "SET SESSION time_zone='invalid-set-init-zone'", expect_error=True,
                expected_password=SEED)
            run_case(connection, cases, 'password_session_scope',
                'SET SESSION validate_password_length=8', expect_error=True,
                expected_password=SEED)

            probes = (
                ('length', 'GLOBAL validate_password_length=3', (4, 1, 1, 1)),
                ('mixed_case', 'GLOBAL validate_password_mixed_case_count=5', (12, 5, 1, 1)),
                ('number', 'GLOBAL validate_password_number_count=9', (12, 1, 9, 1)),
                ('special', 'GLOBAL validate_password_special_char_count=9', (12, 1, 1, 9)),
                ('multiple_length_last', 'GLOBAL validate_password_mixed_case_count=2, '
                 'GLOBAL validate_password_number_count=3, '
                 'GLOBAL validate_password_special_char_count=1, '
                 'GLOBAL validate_password_length=3', (8, 2, 3, 1)),
                ('multiple_length_first', 'GLOBAL validate_password_length=3, '
                 'GLOBAL validate_password_mixed_case_count=2, '
                 'GLOBAL validate_password_number_count=3, '
                 'GLOBAL validate_password_special_char_count=1', (8, 2, 3, 1)),
                ('duplicate_assignment', 'GLOBAL validate_password_length=2, '
                 'GLOBAL validate_password_number_count=7, '
                 'GLOBAL validate_password_number_count=1', (10, 1, 1, 1)),
                ('mixed_user_password', '@set_init_a=13, '
                 'GLOBAL validate_password_number_count=6, '
                 '@set_init_b=@set_init_a+1', (9, 1, 6, 1)),
                ('length_default', 'GLOBAL validate_password_length=DEFAULT', (4, 1, 1, 1)),
                ('all_defaults', ', '.join('GLOBAL ' + PASSWORD_VARS[i] + '=DEFAULT'
                                          for i in (1, 2, 3, 0)), (0, 0, 0, 0)),
            )
            for name, assignments, expected in probes:
                set_password_state(connection, SEED)
                run_case(connection, cases, 'password_' + name, 'SET ' + assignments,
                         expected_password=expected)
            run_case(connection, cases, 'mixed_user_password_values', 'DO 1',
                check='SELECT @set_init_a, @set_init_b', expected_rows=[[13, 14]])
            set_password_state(connection, SEED)
            run_case(connection, cases, 'invalid_password_value',
                "SET GLOBAL validate_password_number_count='not-a-number'", expect_error=True,
                expected_password=SEED)
            # The first assignment is valid; a later conversion fails. The
            # existing executor leaves that assignment applied and skips cascade.
            run_case(connection, cases, 'later_assignment_error',
                'SET GLOBAL validate_password_number_count=7, '
                "GLOBAL validate_password_special_char_count='not-a-number'", expect_error=True,
                expected_password=(8, 1, 7, 1))
            set_password_state(connection, SEED)
            unprivileged = dict(dsn, user=username, password=test_password)
            with pymysql.connect(**unprivileged) as limited:
                run_case(limited, cases, 'unprivileged_session_set',
                    'SET SESSION ob_query_timeout=30000000',
                    check='SELECT @@session.ob_query_timeout', expected_rows=[[30000000]])
                run_case(limited, cases, 'unprivileged_global_password',
                    'SET GLOBAL validate_password_number_count=6', expect_error=True)
                run_case(limited, cases, 'unprivileged_global_ordinary',
                    'SET GLOBAL ob_query_timeout=30000000', expect_error=True)
            result['behavior']['after_privilege_checks'] = wait_password(connection, SEED)
        finally:
            try:
                set_password_state(connection, original)
                result['restored_password_settings'] = True
            finally:
                if created:
                    sql(connection, 'DROP USER %s@%s', (username, '%'))
                result['temporary_account_removed'] = True


def benchmark(dsn, iterations):
    def setup(connection):
        for statement in SESSION_SETUP:
            sql(connection, statement)

    samples = {'existing_connection_five_sets': [], 'connect_five_sets_close': []}
    with pymysql.connect(**dsn) as connection:
        for _ in range(5):
            setup(connection)
        for _ in range(iterations):
            started = time.perf_counter()
            setup(connection)
            samples['existing_connection_five_sets'].append((time.perf_counter() - started) * 1000)
    for i in range(iterations + 5):
        started = time.perf_counter()
        with pymysql.connect(**dsn) as connection:
            setup(connection)
        elapsed = (time.perf_counter() - started) * 1000
        if i >= 5:
            samples['connect_five_sets_close'].append(elapsed)
    return {name: {'iterations': len(values), 'median_ms': statistics.median(values),
                   'p95_ms': sorted(values)[math.ceil(len(values) * 0.95) - 1],
                   'total_seconds': sum(values) / 1000, 'samples_ms': values}
            for name, values in samples.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=2897)
    parser.add_argument('--user', default='root')
    parser.add_argument('--password-env', default='SEEKDB_TEST_PASSWORD')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--compare', type=Path)
    parser.add_argument('--benchmark-iterations', type=int, default=0)
    args = parser.parse_args()
    if args.benchmark_iterations < 0:
        parser.error('--benchmark-iterations must be nonnegative')
    dsn = dict(host=args.host, port=args.port, user=args.user,
               password=os.environ.get(args.password_env, ''), autocommit=True,
               charset='utf8mb4', connect_timeout=5, read_timeout=30, write_timeout=30)
    result = {'passed': False, 'behavior': {'cases': []}, 'benchmark': None}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    try:
        regression(dsn, result)
        if args.compare:
            baseline = json.loads(args.compare.read_text())
            assert baseline['passed'], 'reference regression did not pass'
            assert result['behavior'] == baseline['behavior'], 'SET behavior differs from baseline JSON'
            result['comparison_passed'] = True
        if args.benchmark_iterations:
            result['benchmark'] = benchmark(dsn, args.benchmark_iterations)
        result['case_count'] = len(result['behavior']['cases'])
        result['outcome_counts'] = dict(Counter(
            'sql_error' if c['error_code'] is not None else 'success'
            for c in result['behavior']['cases']))
        result['passed'] = True
    except Exception as error:
        result['failure_type'] = type(error).__name__
        # Avoid persisting connection exceptions that might embed credentials.
        if isinstance(error, AssertionError):
            result['failure'] = str(error)
        raise
    finally:
        args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k not in ('behavior', 'benchmark')}, indent=2))


if __name__ == '__main__':
    main()
