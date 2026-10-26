#!/usr/bin/env python3
"""Audit the M10 baseline, per-API decisions and final validation artifacts."""
import argparse
from collections import Counter
import csv
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--out', type=Path, default=root / 'evidence/m10/compat-next-20261026')
args = parser.parse_args()
out = args.out.resolve()
base = (out / 'BASE_HEAD.txt').read_text().strip()
baseline = list(csv.DictReader(io.StringIO(subprocess.check_output(
    ['git', 'show', base + ':compat/cuda-api-ledger.csv'], cwd=root, text=True))))
with (root / 'compat/cuda-api-ledger.csv').open() as stream:
    current = list(csv.DictReader(stream))
old = {r['api_name']: r for r in baseline}
new = {r['api_name']: r for r in current}
assert old.keys() == new.keys()
selected = [r for r in baseline if r['target_surface'] == 'PUBLIC_RUNTIME_API'
            and r['current_status'] != 'IMPLEMENTED']
assert len(selected) == 159
frozen = json.loads((out / 'baseline-inventory.json').read_text())
assert frozen == {'BASE_HEAD': base, 'public_noncomplete': [
    {'api': r['api_name'], 'family': r['family'], 'status': r['current_status'],
     'notes': r['notes']} for r in selected]}
with (out / 'api-review.csv').open() as stream:
    reviews = list(csv.DictReader(stream))
assert len(reviews) == 159
assert {r['api'] for r in reviews} == {r['api_name'] for r in selected}
classes = {'ARCHITECTURE_EXTENSION', 'COREX_BACKEND', 'HARDWARE_ENVIRONMENT', 'LOW_CURRENT_VALUE'}
terminal = {'IMPLEMENTED', 'PARTIAL_IMPLEMENTED', 'GROUND_TRUTH_BLOCKED', 'BACKEND_UNSUPPORTED'}
for row in reviews:
    api = row['api']
    assert row['baseline_status'] == old[api]['current_status']
    assert row['final_status'] == new[api]['current_status'] and row['final_status'] in terminal
    assert row['family'] == new[api]['family']
    assert row['remaining_class'] in classes
    assert not row['secondary_class'] or row['secondary_class'] in classes
    assert row['remaining_limit'] == new[api]['notes']
    assert row['next_action'] and row['experiment'] and row['result']
    for path in row['evidence'].split(';'):
        assert (root / path.strip()).is_file(), path
changed = {api for api in old if old[api] != new[api]}
packed = {'cudaGraphAddKernelNode', 'cudaGraphKernelNodeGetParams',
          'cudaGraphKernelNodeSetParams', 'cudaGraphExecKernelNodeSetParams'}
sharing = {'cudaMemPoolExportPointer', 'cudaMemPoolExportToShareableHandle',
           'cudaMemPoolImportFromShareableHandle', 'cudaMemPoolImportPointer'}
external = {'cudaImportExternalMemory', 'cudaDestroyExternalMemory',
            'cudaImportExternalSemaphore', 'cudaDestroyExternalSemaphore'}
assert changed == packed | sharing | external | {'cudaGetDriverEntryPoint', 'cudaMemPoolCreate',
    'cudaLibraryGetKernel', 'cudaLibraryGetKernelCount', 'cudaLibraryUnload'}
status_changes = {api for api in old if old[api]['current_status'] != new[api]['current_status']}
assert status_changes == sharing | external
assert all(old[api]['current_status'] == 'OUT_OF_SCOPE_CURRENT' and
           new[api]['current_status'] == 'GROUND_TRUTH_BLOCKED' for api in status_changes)
public = [r for r in current if r['target_surface'] == 'PUBLIC_RUNTIME_API']
counts = Counter(r['current_status'] for r in public)
assert len(public) == 266
assert counts == {'IMPLEMENTED': 107, 'PARTIAL_IMPLEMENTED': 75,
                  'GROUND_TRUTH_BLOCKED': 71, 'BACKEND_UNSUPPORTED': 13}
assert sum(old[r['api']]['current_status'] == 'PARTIAL_IMPLEMENTED' for r in reviews) == 75

checks = {
    'build.stdout.log': ['G8C_BUILD=PASS', 'G8C_ABI_SURFACE=PASS', 'M1_S3_PROTOCOL_GOLDEN=PASS'],
    'static.stdout.log': ['STATIC_QUALIFICATION=PASS', 'M3_S8_SCHEMA_REPRODUCIBLE=PASS',
                         'M2_S3_DUPLICATE_OPCODE=REJECTED', 'M2_S4_BACKEND_SEAM=PASS'],
    'validation.stdout.log': ['COMPAT_NEXT=PASS', 'packed-native=-11', 'prerequisites-native=0',
        'pool-sharing-runtime-native=0', 'packed-remote=0', 'packed-compiler-remote=0',
        'library-remote=0', 'graphs-regression=0'],
    'packed-native.stdout.log': ['cuModuleGetFunction', 'cuGraphCreate', 'PACKED_ADD_BEGIN form=extra'],
    'packed-canonical-native.stdout.log': ['PACKED_ADD_BEGIN form=kernelParams',
        'PACKED_DATA=6 expected=6', 'PACKED_DATA=10 expected=10', 'NATIVE_GRAPH_PACKED=PASS'],
    'packed-remote.stdout.log': ['REMOTE_GRAPH_PACKED=PASS', 'REMOTE_PACKED_DATA=6 expected=6',
        'REMOTE_PACKED_DATA=10 expected=10', 'REMOTE_PACKED_DATA=18 expected=18',
        'REMOTE_PACKED_DATA=22 expected=22', '=801 expected=801'],
    'packed-compiler-remote.stdout.log': ['COMPILER_PACKED_PADDING_EMPTY_CAPTURE=PASS'],
    'library-remote.stdout.log': ['LIBRARY_EXPANSION_REMOTE=PASS', 'LIBRARY_DATA from_data=2 value=49 PASS'],
    'prerequisites-native.stdout.log': ['NATIVE_DEVICE_COUNT=1', 'POOL_SUPPORTED_HANDLE_TYPES=1',
        'POOL_EXPORT_POINTER_AFTER_HANDLE=0', 'cuMemPoolImportPointer(&alias,imported,&data)=801',
        'cuArrayCreate(&array,&d)=801', 'cuArray3DCreate(&array,&d3)=801',
        'cuMipmappedArrayCreate(&mip,&d3,3)=801', 'cuMemAllocManaged(&managed,4096,CU_MEM_ATTACH_GLOBAL)=801'],
    'pool-sharing-runtime-native.stdout.log': ['RUNTIME_POOL_SHARING_PROBE=COMPLETE',
        'RUNTIME_POOL_CROSS_PROCESS_IMPORT bytes=4096 result=0',
        'RUNTIME_POOL_CROSS_PROCESS_IMPORT bytes=4194304 result=0', 'RUNTIME_POOL_CROSS_PROCESS_DATA=90'],
    'interop-environment.txt': ['nvscisync: None', 'nvscibuf: None', 'vulkan: None', 'EGL: None',
        'cuImportExternalMemory SYMBOL=PRESENT', 'cuImportExternalSemaphore SYMBOL=PRESENT'],
    'graphs-regression.stdout.log': ['GRAPHS_RUN=PASS'],
    'final-contracts.stdout.log': ['API_CONTRACTS=PASS'],
    'final-evidence-links.stdout.log': ['EVIDENCE_LINKS=PASS'],
}
for name, markers in checks.items():
    log = (out / name).read_text()
    for marker in markers:
        assert marker in log, (name, marker)
for path in out.glob('*.exit-code.txt'):
    assert int(path.read_text().strip()) == (-11 if path.name == 'packed-native.exit-code.txt' else 0), path
assert not (out / 'validation.stderr.log').read_text()
pool_log = (out / 'pool-sharing-runtime-native.stdout.log').read_text()
exporter, importer = re.search(r'POOL_EXPORTER_PID=(\d+) IMPORTER_PID=(\d+)', pool_log).groups()
assert exporter != importer
assert pool_log.count('RUNTIME_POOL_CROSS_PROCESS_DATA=90') == 2
assert 'TOPOLOGY=independent client -> localhost TCP -> CRX9/V3 -> runtime_server -> CoreX' in (out / 'ENVIRONMENT.txt').read_text()
assert 'SERVER_PID=' in (out / 'ENVIRONMENT.txt').read_text()
assert 'dist/bin/runtime_server # PID=' in (out / 'COMMANDS.txt').read_text()

# This batch reuses the native server path, wire ABI and codegen unchanged.
for name in ['server/corex_graph_runtime.inc', 'src/corex_capture_runtime.inc',
             'schema/corex_api_schema.json', 'include/internal/corex_protocol.h']:
    assert (root / name).read_bytes() == subprocess.check_output(['git', 'show', base + ':' + name], cwd=root)
for path in out.rglob('*'):
    assert path.suffix not in {'.o', '.so', '.a', '.c', '.h', '.cubin', '.fatbin', '.pyc'}, path
for line in (out / 'VALIDATED_SOURCES.sha256').read_text().splitlines():
    digest, name = line.split('  ', 1)
    assert hashlib.sha256((root / name).read_bytes()).hexdigest() == digest, name
document = (root / 'docs/COMPATIBILITY_NEXT.md').read_text()
class_counts = Counter(row['remaining_class'] for row in reviews)
for name, count in class_counts.items():
    assert f'| {name} | {count} |' in document
summary = {'BASE_HEAD': base, 'PUBLIC_APIS_REVIEWED': 159, 'PARTIAL_APIS_REVIEWED': 75,
           'PUBLIC_STATUS_COUNTS': dict(counts), 'REMAINING_CLASSES': dict(class_counts),
           'PRACTICAL_EXTENSIONS': sorted(packed | {'cudaGetDriverEntryPoint'}),
           'PRIOR_EXCLUSIONS_RECLASSIFIED': sorted(status_changes),
           'UPGRADED_TO_IMPLEMENTED': [], 'VALIDATION': 'PASS', 'AUDIT': 'PASS'}
(out / 'FINAL_AUDIT.json').write_text(json.dumps(summary, indent=2) + '\n')
print(json.dumps(summary, indent=2))
print('COMPAT_NEXT_AUDIT=PASS')
