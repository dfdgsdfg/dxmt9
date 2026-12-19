#!/usr/bin/env python3
"""Forward dual codegen: formal/specs/pe_tables.toml -> C++ (.inc) + TLA+ (.tla).

Replaces the 6 transitional C++ -> TLA+ reverse-extraction scripts so formal/ is
the single canonical source of truth for both C++ PE transition/settlement/
StateBlock/semantic-producer/commit tables and their TLA+ twin modules.
"""

from __future__ import annotations

import argparse
import difflib
from pathlib import Path
import sys
import tomllib

REPO_ROOT = Path(__file__).resolve().parents[2]
SPEC_PATH = REPO_ROOT / "formal/specs/pe_tables.toml"


def _tla_bool(val: str) -> str:
    if val == "True":
        return "TRUE"
    if val == "False":
        return "FALSE"
    raise ValueError(f"expected True/False, got {val!r}")


def _emit_recorder_transition(data: dict) -> tuple[str, str]:
    sw_rows = [r["row"] for r in data["recorder_transition"]["state_write"]]
    ap_rows = [r["row"] for r in data["recorder_transition"]["append"]]

    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
    ]
    for r in sw_rows:
        cpp_lines.append(f"DXMT9_PE_STATE_WRITE_ROW({', '.join(r)})")
    cpp_lines.append("")
    for r in ap_rows:
        cpp_lines.append(f"DXMT9_PE_APPEND_ROW({', '.join(r)})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeRecorderTransitionTable ----",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml.  Do not hand-edit.",
        " ***************************************************************************)",
        "StateWriteTable == <<",
    ]
    for idx, r in enumerate(sw_rows):
        comma = "," if idx + 1 < len(sw_rows) else ""
        tla_lines.append(
            f'  [phase |-> "{r[0]}", origin |-> "{r[1]}", liveEquals |-> "{r[2]}", '
            f'pendingContains |-> "{r[3]}", kind |-> "{r[4]}", '
            f"writeLive |-> {_tla_bool(r[5])}, writePending |-> {_tla_bool(r[6])}, "
            f"writeRecorded |-> {_tla_bool(r[7])}, directOrderedCall |-> {_tla_bool(r[8])}, "
            f'semanticTransition |-> "{r[9]}"]{comma}'
        )
    tla_lines += [">>", "AppendTable == <<"]
    for idx, r in enumerate(ap_rows):
        comma = "," if idx + 1 < len(ap_rows) else ""
        tla_lines.append(
            f'  [phase |-> "{r[0]}", appendSucceeded |-> "{r[1]}", '
            f'explicitDiscard |-> "{r[2]}", next |-> "{r[3]}", '
            f"consumeRepresentedPending |-> {_tla_bool(r[4])}, "
            f"retainPreparedProjection |-> {_tla_bool(r[5])}, "
            f"recordDurable |-> {_tla_bool(r[6])}, valid |-> {_tla_bool(r[7])}]{comma}"
        )
    tla_lines += [">>", "====", ""]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def _emit_recorder_settlement(data: dict) -> tuple[str, str]:
    rows = [r["row"] for r in data["recorder_settlement"]["rows"]]
    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
        "// point, result, action, accepted record, retryable, rollback, poison",
    ]
    for r in rows:
        cpp_lines.append(f"DXMT9_PE_RECORDER_SETTLEMENT_ROW({', '.join(r)})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeRecorderSettlementTable ----",
        "EXTENDS Naturals, Sequences",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml.",
        " * Do not hand-edit. This is the composed model/code row binding.",
        " ***************************************************************************)",
        "SettlementRows == <<",
    ]
    for idx, r in enumerate(rows):
        comma = "," if idx + 1 < len(rows) else ""
        tla_lines.append(
            f'  [point |-> "{r[0]}", result |-> "{r[1]}", action |-> "{r[2]}", '
            f"acceptedRecord |-> {_tla_bool(r[3])}, retryable |-> {_tla_bool(r[4])}, "
            f"rollbackEmitter |-> {_tla_bool(r[5])}, poison |-> {_tla_bool(r[6])}]{comma}"
        )
    tla_lines += [
        ">>",
        "SettlementMatches(point, result, action, acceptedRecord, retryable,",
        "                  rollbackEmitter, poison) ==",
        "  \\E i \\in 1..Len(SettlementRows) :",
        "    LET row == SettlementRows[i] IN",
        "      /\\ row.point = point /\\ row.result = result",
        "      /\\ row.action = action /\\ row.acceptedRecord = acceptedRecord",
        "      /\\ row.retryable = retryable",
        "      /\\ row.rollbackEmitter = rollbackEmitter /\\ row.poison = poison",
        "====",
        "",
    ]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def _emit_stateblock_transition(data: dict) -> tuple[str, str]:
    rows = [r["row"] for r in data["stateblock_transition"]["rows"]]
    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
        "// phase, event, next, action, candidate effect, staged-ref effect, capture effect",
    ]
    for r in rows:
        cpp_lines.append(f"DXMT9_PE_STATEBLOCK_ROW({', '.join(r)})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeStateBlockTransitionTable ----",
        "EXTENDS Naturals, Sequences",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml.",
        " * Do not hand-edit. This is the StateBlock model/code row binding.",
        " ***************************************************************************)",
        "StateBlockRows == <<",
    ]
    for idx, r in enumerate(rows):
        comma = "," if idx + 1 < len(rows) else ""
        tla_lines.append(
            f'  [phase |-> "{r[0]}", event |-> "{r[1]}", next |-> "{r[2]}", '
            f'action |-> "{r[3]}", candidateEffect |-> "{r[4]}", '
            f'stagedRefEffect |-> "{r[5]}", captureEffect |-> "{r[6]}"]{comma}'
        )
    tla_lines += [
        ">>",
        "StateBlockMatches(phase, event, next, action, candidateEffect,",
        "                  stagedRefEffect, captureEffect) ==",
        "  \\E i \\in 1..Len(StateBlockRows) :",
        "    LET row == StateBlockRows[i] IN",
        "      /\\ row.phase = phase",
        "      /\\ row.event = event",
        "      /\\ row.next = next",
        "      /\\ row.action = action",
        "      /\\ row.candidateEffect = candidateEffect",
        "      /\\ row.stagedRefEffect = stagedRefEffect",
        "      /\\ row.captureEffect = captureEffect",
        "====",
        "",
    ]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def _emit_stateblock_value(data: dict) -> tuple[str, str]:
    rows = [r["row"] for r in data["stateblock_value"]["rows"]]
    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
        "// event, action, preserve tracked set, refresh snapshot, publish live, poison",
    ]
    for r in rows:
        cpp_lines.append(f"DXMT9_PE_STATEBLOCK_VALUE_ROW({', '.join(r)})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeStateBlockValueTable ----",
        "EXTENDS Naturals, Sequences",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml.",
        " * Do not hand-edit. This is the repeated-value model/code row binding.",
        " ***************************************************************************)",
        "StateBlockValueRows == <<",
    ]
    for idx, r in enumerate(rows):
        comma = "," if idx + 1 < len(rows) else ""
        tla_lines.append(
            f'  [event |-> "{r[0]}", action |-> "{r[1]}", '
            f"preserveTrackedSet |-> {_tla_bool(r[2])}, "
            f"refreshSnapshot |-> {_tla_bool(r[3])}, "
            f"publishLive |-> {_tla_bool(r[4])}, poison |-> {_tla_bool(r[5])}]{comma}"
        )
    tla_lines += [
        ">>",
        "StateBlockValueMatches(event, action, preserveTrackedSet,",
        "                       refreshSnapshot, publishLive, poison) ==",
        "  \\E i \\in 1..Len(StateBlockValueRows) :",
        "    LET row == StateBlockValueRows[i] IN",
        "      /\\ row.event = event /\\ row.action = action",
        "      /\\ row.preserveTrackedSet = preserveTrackedSet",
        "      /\\ row.refreshSnapshot = refreshSnapshot",
        "      /\\ row.publishLive = publishLive /\\ row.poison = poison",
        "====",
        "",
    ]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def _emit_semantic_producer(data: dict) -> tuple[str, str]:
    rows = [r["row"] for r in data["semantic_producer"]["rows"]]
    names = [r[0] for r in rows]
    recs = [r[1] for r in rows]
    if len(names) != len(set(names)) or len(recs) != len(set(recs)):
        raise ValueError("semantic_producer names and record types must be unique")

    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
    ]
    for r in rows:
        cpp_lines.append(f"DXMT9_PE_SEMANTIC_PRODUCER_ENTRY({r[0]}, {r[1]}, {r[2]})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeRecorderSemanticProjectionTable ----",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml. Do not hand-edit.",
        " ***************************************************************************)",
        "EXTENDS Naturals, Sequences",
        "SemanticProducerTable == <<",
    ]
    for idx, r in enumerate(rows):
        comma = "," if idx + 1 < len(rows) else ""
        tla_lines.append(
            f'  [producer |-> "{r[0]}", record |-> "{r[1]}", category |-> "{r[2]}"]{comma}'
        )
    tla_lines += [
        ">>",
        "SemanticProducers == {SemanticProducerTable[i].producer : "
        "i \\in 1..Len(SemanticProducerTable)}",
        "SemanticRecords == {SemanticProducerTable[i].record : "
        "i \\in 1..Len(SemanticProducerTable)}",
        "SemanticCategories == {SemanticProducerTable[i].category : "
        "i \\in 1..Len(SemanticProducerTable)}",
        "====",
        "",
    ]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def _emit_commit_transition(data: dict) -> tuple[str, str]:
    rows = [r["row"] for r in data["commit_transition"]["rows"]]
    cpp_lines = [
        "// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.",
        "// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla",
        "// phase, event, next, action, guard",
    ]
    for r in rows:
        cpp_lines.append(f"DXMT9_PE_COMMIT_ROW({', '.join(r)})")
    cpp_lines.append("")

    tla_lines = [
        "---- MODULE PeRecorderCommitTable ----",
        "EXTENDS Naturals, Sequences",
        "(***************************************************************************",
        " * Generated from formal/specs/pe_tables.toml.  Do not hand-edit.",
        " * This table is a freshness/isomorphism witness for the PE commit algebra.",
        " ***************************************************************************)",
        "CommitRows == <<",
    ]
    for idx, r in enumerate(rows):
        phase, event, nxt, action, _guard = r
        derived = {
            "preserveRetryBytes": "TRUE" if action == "Retry" else "FALSE",
            "commandAccepted": "TRUE" if action == "AcceptCommand" else "FALSE",
            "objectDestroy": "TRUE" if action in {"DestroyAlias", "DestroyParent"} else "FALSE",
            "resetBuilder": "TRUE" if action in {"ResetBuilder", "DiscardAll"} else "FALSE",
            "advanceWarmEpoch": "TRUE" if action == "AdvanceWarmEpoch" else "FALSE",
        }
        comma = "," if idx + 1 < len(rows) else ""
        tla_lines.append(
            f'  [phase |-> "{phase}", event |-> "{event}", next |-> "{nxt}", '
            f'action |-> "{action}", '
            f"preserveRetryBytes |-> {derived['preserveRetryBytes']}, "
            f"commandAccepted |-> {derived['commandAccepted']}, "
            f"objectDestroy |-> {derived['objectDestroy']}, "
            f"resetBuilder |-> {derived['resetBuilder']}, "
            f"advanceWarmEpoch |-> {derived['advanceWarmEpoch']}]{comma}"
        )
    tla_lines += [
        ">>",
        "CommitMatches(phase, event, next, action, preserveRetryBytes,",
        "              commandAccepted, objectDestroy, resetBuilder,",
        "              advanceWarmEpoch) ==",
        "  \\E i \\in 1..Len(CommitRows) :",
        "    LET row == CommitRows[i] IN",
        '      /\\ (row.phase = "Any" \\/ row.phase = phase)',
        "      /\\ row.event = event",
        "      /\\ row.next = next",
        "      /\\ row.action = action",
        "      /\\ row.preserveRetryBytes = preserveRetryBytes",
        "      /\\ row.commandAccepted = commandAccepted",
        "      /\\ row.objectDestroy = objectDestroy",
        "      /\\ row.resetBuilder = resetBuilder",
        "      /\\ row.advanceWarmEpoch = advanceWarmEpoch",
        "====",
        "",
    ]
    return "\n".join(cpp_lines), "\n".join(tla_lines)


def generate_all(spec_path: Path = SPEC_PATH) -> dict[Path, str]:
    data = tomllib.loads(spec_path.read_text(encoding="utf-8"))
    outputs: dict[Path, str] = {}

    specs = [
        (
            _emit_recorder_transition,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_transition_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeRecorderTransitionTable.tla",
        ),
        (
            _emit_recorder_settlement,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_recorder_settlement_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeRecorderSettlementTable.tla",
        ),
        (
            _emit_stateblock_transition,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_stateblock_transition_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeStateBlockTransitionTable.tla",
        ),
        (
            _emit_stateblock_value,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_stateblock_value_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeStateBlockValueTable.tla",
        ),
        (
            _emit_semantic_producer,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_semantic_producer_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeRecorderSemanticProjectionTable.tla",
        ),
        (
            _emit_commit_transition,
            REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_commit_transition_table.generated.inc",
            REPO_ROOT / "formal/tla/generated/PeRecorderCommitTable.tla",
        ),
    ]
    for emitter, cpp_path, tla_path in specs:
        cpp_text, tla_text = emitter(data)
        outputs[cpp_path] = cpp_text
        outputs[tla_path] = tla_text
    return outputs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify zero drift for all 12 C++ and TLA+ outputs")
    parser.add_argument("--spec", type=Path, default=SPEC_PATH)
    args = parser.parse_args(argv)

    outputs = generate_all(args.spec)
    if args.check:
        drifted = False
        for path, expected in sorted(outputs.items()):
            rel = path.relative_to(REPO_ROOT).as_posix()
            if not path.is_file():
                print(f"gen_pe_formal_tables: missing {rel}", file=sys.stderr)
                drifted = True
                continue
            actual = path.read_text(encoding="utf-8")
            if actual != expected:
                diff = difflib.unified_diff(
                    actual.splitlines(keepends=True),
                    expected.splitlines(keepends=True),
                    fromfile=rel,
                    tofile=f"expected:{rel}",
                )
                sys.stderr.writelines(diff)
                print(f"gen_pe_formal_tables: DRIFT in {rel}", file=sys.stderr)
                drifted = True
        return 1 if drifted else 0

    for path, content in sorted(outputs.items()):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    print(f"gen_pe_formal_tables: wrote {len(outputs)} outputs (6 C++ .inc + 6 TLA+ .tla)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
