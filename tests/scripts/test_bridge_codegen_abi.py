#!/usr/bin/env python3

from __future__ import annotations

import importlib.util
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
GENERATOR_PATH = REPO_ROOT / "scripts" / "codegen" / "gen_wine_bridge.py"

SPEC = importlib.util.spec_from_file_location("gen_wine_bridge", GENERATOR_PATH)
assert SPEC is not None and SPEC.loader is not None
GENERATOR = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = GENERATOR
SPEC.loader.exec_module(GENERATOR)


class BridgeCodegenAbiTest(unittest.TestCase):
    def write_schema(
        self, directory: Path, text: str, filename: str = "schema.h"
    ) -> Path:
        path = directory / filename
        path.write_text(text)
        return path

    def hash_schema(self, path: Path) -> int:
        protos = GENERATOR.collect_prototypes([path])
        records = GENERATOR.collect_record_schemas([path])
        enums = GENERATOR.collect_enum_schemas([path])
        return GENERATOR.compute_bridge_abi_hash(protos, records, enums)

    def test_diagnostic_report_is_part_of_device_abi(self) -> None:
        records = GENERATOR.collect_record_schemas([GENERATOR.DEVICE_C_HEADER])
        report = next(r for r in records if r.name == "D9CDiagnosticReport")
        self.assertIn("char payload[D9C_DIAGNOSTIC_REPORT_BYTES]", report.fields)
        self.assertTrue(any("D9C_DIAGNOSTIC_REPORT_BYTES" in line for line in report.layout_context))
        original = GENERATOR.compute_bridge_abi_hash([], [report])
        changed = GENERATOR.RecordSchema(report.name, report.fields + ("uint64_t added",), report.layout_context)
        self.assertNotEqual(original, GENERATOR.compute_bridge_abi_hash([], [changed]))

    def test_deterministic_for_identical_schema(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = self.write_schema(
                Path(temporary),
                """
typedef struct D9CTestRecord {
  uint32_t first;
  uint16_t second;
} D9CTestRecord;
void dxmt9c_alpha(D9CDevice *device, D9CTestRecord *output);
""",
            )
            first = self.hash_schema(path)
            second = self.hash_schema(path)
            self.assertEqual(first, second)
            self.assertNotEqual(first, 0)

    def test_prototype_declaration_order_changes_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = self.write_schema(
                directory,
                """
typedef struct D9CTestRecord { uint32_t value; } D9CTestRecord;
void dxmt9c_alpha(D9CDevice *device);
void dxmt9c_beta(D9CDevice *device);
""",
            )
            second = self.write_schema(
                directory,
                """
typedef struct D9CTestRecord { uint32_t value; } D9CTestRecord;
void dxmt9c_beta(D9CDevice *device);
void dxmt9c_alpha(D9CDevice *device);
""",
                "reordered.h",
            )
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(second))

    def test_pointed_record_layout_mutation_changes_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = self.write_schema(
                directory,
                """
typedef struct D9CTestRecord {
  uint32_t value;
} D9CTestRecord;
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
            )
            second = self.write_schema(
                directory,
                """
typedef struct D9CTestRecord {
  uint32_t value;
  uint32_t layout_mutation;
} D9CTestRecord;
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
                "mutated.h",
            )
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(second))

    def test_packing_context_mutation_changes_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = self.write_schema(
                directory,
                """
#pragma pack(push, 1)
typedef struct D9CTestRecord {
  uint32_t value;
  uint16_t tail;
} D9CTestRecord;
#pragma pack(pop)
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
            )
            second = self.write_schema(
                directory,
                """
#pragma pack(push, 2)
typedef struct D9CTestRecord {
  uint32_t value;
  uint16_t tail;
} D9CTestRecord;
#pragma pack(pop)
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
                "packed-mutated.h",
            )
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(second))

    def test_array_extent_macro_context_changes_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = self.write_schema(
                directory,
                """
#define D9C_TEST_EXTENT 4
typedef struct D9CTestRecord {
  uint32_t values[D9C_TEST_EXTENT];
} D9CTestRecord;
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
            )
            second = self.write_schema(
                directory,
                """
#define D9C_TEST_EXTENT 8
typedef struct D9CTestRecord {
  uint32_t values[D9C_TEST_EXTENT];
} D9CTestRecord;
void dxmt9c_read(D9CDevice *device, D9CTestRecord *output);
""",
                "array-mutated.h",
            )
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(second))

    def test_repository_schema_contributes_records_and_opcode_order(self) -> None:
        device_header = GENERATOR.DEVICE_C_HEADER
        unix_schema = REPO_ROOT / "src" / "winemetal" / "winemetal_unix_schema.h"
        protos = GENERATOR.collect_prototypes([unix_schema, device_header])
        records = GENERATOR.collect_record_schemas(
            [unix_schema, device_header, GENERATOR.WINEMETAL_THUNKS_HEADER]
        )
        canonical = GENERATOR.canonicalize_schema(protos, records)

        self.assertEqual(len(protos), 102)
        self.assertEqual(protos[0].name, "dxmt9c_factory_create")
        self.assertEqual(protos[-1].name, "dxmt9c_set_runtime_config")
        self.assertIn("op|ordinal=0|dxmt9c_factory_create|", canonical)
        self.assertIn(
            "op|ordinal=101|dxmt9c_set_runtime_config|", canonical
        )
        record_names = {record.name for record in records}
        self.assertIn("D9CCommandChunk", record_names)
        self.assertIn("D9CSharedQueueProgress", record_names)
        self.assertIn("D9CWsiSurfaceBinding", record_names)
        self.assertIn("D9CRuntimeConfig", record_names)
        self.assertIn("Dxmt9WinemetalAbiHashParams", record_names)
        self.assertIn("layout-context|", canonical)
        self.assertNotEqual(GENERATOR.compute_bridge_abi_hash(protos, records), 0)

        # Completion-only calls are part of the ABI hash and generated WoW64
        # dispatch, not hand-authored function-pointer fallback slots.
        names = {proto.name for proto in protos}
        self.assertFalse(any("render_tape" in name for name in names))
        self.assertIn("dxmt9c_device_get_shared_progress", names)
        self.assertIn("dxmt9c_query_get_data_wait_hint", names)
        self.assertIn("dxmt9c_device_upload_shared_ring_ranges", names)
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "completion-dispatch.cpp"
            GENERATOR.write_server_cpp(output, "ops.h", protos)
            generated = output.read_text()
        self.assertIn("thunk_wow64_dxmt9c_device_get_shared_progress", generated)
        self.assertIn("thunk_wow64_dxmt9c_device_upload_shared_ring_ranges", generated)
        self.assertIn("ScopedWow64ClientCall wow64_client_call;", generated)
        self.assertIn("native_chunk.records.hi != 0u", generated)
        self.assertIn("0x100000000ull - native_chunk.recordBytes", generated)

    def test_trace_batch_header_is_resolved_and_hashed(self) -> None:
        records = GENERATOR.collect_record_schemas([GENERATOR.DEVICE_C_HEADER])
        batch = next(r for r in records if r.name == "D9CTraceBatch")
        original = GENERATOR.compute_bridge_abi_hash([], [batch])
        changed = GENERATOR.RecordSchema(
            batch.name, batch.fields + ("uint64_t added",), batch.layout_context
        )
        self.assertNotEqual(original, GENERATOR.compute_bridge_abi_hash([], [changed]))

    def test_unresolved_include_raises(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = self.write_schema(
                Path(temporary),
                '#include "nonexistent_bridge_header.h"\nvoid dxmt9c_alpha(D9CDevice *device);\n',
            )
            with self.assertRaises(FileNotFoundError):
                GENERATOR.load_schema_text(path)

    def test_enum_value_and_order_mutations_change_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            first = self.write_schema(
                directory,
                """
typedef enum D9CTestEnum {
  D9C_TEST_A = 1,
  D9C_TEST_B = 2,
} D9CTestEnum;
void dxmt9c_alpha(D9CDevice *device);
""",
            )
            val_mut = self.write_schema(
                directory,
                """
typedef enum D9CTestEnum {
  D9C_TEST_A = 1,
  D9C_TEST_B = 3,
} D9CTestEnum;
void dxmt9c_alpha(D9CDevice *device);
""",
                "val-mut.h",
            )
            order_mut = self.write_schema(
                directory,
                """
typedef enum D9CTestEnum {
  D9C_TEST_B = 2,
  D9C_TEST_A = 1,
} D9CTestEnum;
void dxmt9c_alpha(D9CDevice *device);
""",
                "order-mut.h",
            )
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(val_mut))
            self.assertNotEqual(self.hash_schema(first), self.hash_schema(order_mut))
        repo_enums = GENERATOR.collect_enum_schemas(
            [GENERATOR.DEVICE_C_HEADER, GENERATOR.WINEMETAL_THUNKS_HEADER]
        )
        all_entries = [entry for e in repo_enums for entry in e.enumerators]
        self.assertTrue(any("D9C_COMMAND_RECORD_" in entry for entry in all_entries))
        self.assertTrue(any("DXMT9_WINEMETAL_" in entry for entry in all_entries))

    def test_bridge_classification_covers_chunk_and_shared_slot_commit(self) -> None:
        source = (REPO_ROOT / "src" / "winemetal" / "winemetal_bridge.cpp").read_text()
        self.assertIn("dxmt9::bridge::classifyBridgeOpcodeClass(", source)
        self.assertIn("dxmt9::bridge::classifyBridgeOpcodeDetail(", source)
        self.assertEqual(GENERATOR.BRIDGE_OPCODE_CLASS["dxmt9c_device_commit_chunk"], "Draw")
        self.assertEqual(GENERATOR.BRIDGE_OPCODE_DETAIL["dxmt9c_device_commit_chunk"], "CommitChunk")
        self.assertEqual(GENERATOR.BRIDGE_OPCODE_CLASS["dxmt9c_device_ring_doorbell"], "Draw")
        self.assertEqual(GENERATOR.BRIDGE_OPCODE_DETAIL["dxmt9c_device_ring_doorbell"], "CommitChunk")
        self.assertEqual(GENERATOR.BRIDGE_OPCODE_CLASS["dxmt9c_device_reset_transaction"], "Lifecycle")
        self.assertEqual(
            GENERATOR.BRIDGE_OPCODE_DETAIL.get("dxmt9c_device_reset_transaction", "None"),
            "None",
        )


if __name__ == "__main__":
    unittest.main()
