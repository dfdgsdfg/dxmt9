"""R-HARN-TRACE-15 native consumer and immutable structured store round trip."""
import json
import os
import re
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from scripts.tracing.tracing_normalize import adapt
from scripts.tracing.tracing_consumer import derive_expected, qualify_trace
from scripts.tracing.tracing_store import publish_store
from scripts.run_apps.tracing_harness import verify_engine_receipt


def verify(parent, mode='deferred', collectors='dual'):
    env = dict(os.environ, DXMT9_TEST_DRAIN_MODE=mode, DXMT9_TEST_COLLECTOR_MODE=collectors)
    completed = subprocess.run(
        [sys.argv[1], str(parent.resolve())], check=False, timeout=30, env=env
    )
    if completed.returncode == 77:
        raise SystemExit(77)
    completed.check_returncode()
    capture, = parent.glob('dxmt9-tracing-runtime-*')
    capture = capture.resolve()
    qualification = verify_engine_receipt(capture / 'receipt.json',
        json.loads((capture / 'request.json').read_text()), capture / 'trace.pftrace')
    assert qualification['qualified'], qualification
    bundle = adapt(capture / 'trace.pftrace.raw.jsonl', 'auto', run_id='run', process_incarnation='unknown')
    receipt = qualify_trace(capture / 'trace.pftrace', expected=derive_expected(bundle))
    (capture / 'consumer.json').write_text(json.dumps(receipt, indent=2))
    assert receipt['verdict'] == 'qualified', receipt
    normalized = capture / 'normalized.json'
    normalized.write_text(json.dumps(bundle))
    database = capture / 'observations.sqlite'
    store = publish_store(database, run_id='run', attempt_id='attempt',
                          provenance={'test_results': {'shared-diagnostics': {'status': 'pass'}}},
                          bundles=[('engine', normalized)], artifacts=[])
    (capture / 'store-receipt.json').write_text(json.dumps(store, indent=2))
    with sqlite3.connect(database) as db:
        assert db.execute('PRAGMA integrity_check').fetchall() == [('ok',)]
        # Qualify the current catalogue exactly; an old aggregate row count
        # becomes stale when retired counters are removed from the producer.
        catalogue = (ROOT / 'src/dxmt9/perf/dxmt9_perf_counters_report.cpp').read_text()
        fields = re.findall(r'\{"([^\"]+)", CounterEntry::(\w+)\{', catalogue)
        assert fields
        expected_fields = {key for key, _ in fields}
        expected_fields.update(key + '.samples' for key, kind in fields if kind == 'PercentileMs')
        expected_fields.update(key + '.height' for key, kind in fields if kind == 'WidthByHeight')
        observed_fields = db.execute(
            "SELECT schema FROM observation_report WHERE source='perf-report' AND encoding=2 "
            "AND schema!='exact-counter-fixture'"
        ).fetchall()
        assert len(observed_fields) == len(expected_fields)
        assert {row[0] for row in observed_fields} == expected_fields
        assert db.execute("SELECT count(*) FROM observation_report WHERE source='process-memory' AND schema='sample_status'").fetchone()[0] == 1
        assert db.execute("SELECT count(*) FROM observation_field WHERE key='omitted_samples' AND value_exact='3'").fetchone()[0] >= 1
        assert db.execute('PRAGMA foreign_key_check').fetchall() == []
        sources = {r[0] for r in db.execute('SELECT DISTINCT source FROM observation_report')}
        assert {'query-report','perf-report','process-memory',
                'pe-report','queue-report','signpost','renderer'} <= sources, sources
        assert db.execute("SELECT value_exact FROM observation_report WHERE schema='exact-counter-fixture'").fetchone()[0] == str(2**64-1)
        assert db.execute("SELECT payload FROM observation_report WHERE schema='unicode-fragment-fixture'").fetchone()[0] == 'x'*190+'한글'
        assert db.execute("SELECT value_json FROM structural_value WHERE path='/passes/0/id'").fetchone()[0] == str(2**64-1)
        assert db.execute("SELECT count(*) FROM observation_report WHERE status!='complete'").fetchone()[0] == 0
        assert db.execute('SELECT status FROM test_result').fetchall() == [('pass',)]
        assert db.execute("SELECT COUNT(*) FROM observation_report WHERE schema='pe-pc-sample-v1' AND encoding=4 AND status='complete'").fetchone()[0] == 1
        assert db.execute("SELECT COUNT(*) FROM observation_field WHERE key='qpc_frequency'").fetchone()[0] == 1
        print('Shared diagnostic reports:', db.execute('SELECT count(*) FROM observation_report').fetchone()[0], capture)
    engine_receipt = json.loads((capture / 'receipt.json').read_text())
    assert engine_receipt['transport']['mode'] == mode
    if mode == 'async':
        from scripts.tracing.tracing_store import digest
        spool = engine_receipt['raw_spool_artifact']
        assert digest(Path(spool['path'])) == spool['sha256']
        assert Path(spool['path']).stat().st_size == int(spool['bytes'])
    if collectors in ('perfetto', 'unwritable'):
        assert not (capture / 'cpu-supply.csv').exists()
        assert not (capture / 'wait.csv').exists()


if len(sys.argv) > 2:
    parent = Path(sys.argv[2]); parent.mkdir(parents=True, exist_ok=False)
    verify(parent, os.environ.get('DXMT9_TEST_DRAIN_MODE', 'deferred'),
           os.environ.get('DXMT9_TEST_COLLECTOR_MODE', 'dual'))
else:
    with tempfile.TemporaryDirectory() as directory:
        verify(Path(directory), os.environ.get('DXMT9_TEST_DRAIN_MODE', 'deferred'),
               os.environ.get('DXMT9_TEST_COLLECTOR_MODE', 'dual'))
