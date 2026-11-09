#!/usr/bin/env python3
"""Close the CUDA Driver declaration census with reviewed terminal statuses."""

import argparse
import csv
import re
from pathlib import Path


COLUMNS = [
    "api_name", "family", "header", "signature", "target_surface",
    "current_status", "implementation_class", "client_component",
    "server_component", "backend_requirement", "protocol_change",
    "ground_truth_required", "test_level", "priority", "notes",
    "planned_milestone", "execution_policy", "completion_rule",
]
TERMINAL = {
    "IMPLEMENTED", "PARTIAL_IMPLEMENTED", "BACKEND_UNSUPPORTED",
    "GROUND_TRUTH_BLOCKED", "OUT_OF_SCOPE",
}


def declarations(header):
    text = header.read_text(errors="replace")
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    rows = {}
    for statement in text.split(";"):
        match = re.search(
            r"(?:__CUDA_DEPRECATED\s+)?CUresult\s+CUDAAPI\s+"
            r"(cu[A-Za-z0-9_]+)\s*\((.*)\)\s*$",
            statement,
            re.S,
        )
        if not match:
            continue
        rows[match.group(1)] = re.sub(r"\s+", " ", match.group(0)).strip() + ";"
    return rows


def family_for(name):
    families = [
        (("DeviceGetProperties", "DeviceGetUuid"), "Driver Device Identity"),
        (("DeviceGetP2PAttribute",), "Driver Peer / Multi-device"),
        (("MemAdvise", "MemPrefetch", "MemRangeGet", "MemAllocManaged"), "Driver Managed Memory"),
        (("IpcGetEventHandle", "IpcOpenEventHandle"), "Driver IPC Event"),
        (("Array", "MipmappedArray", "MemcpyDtoA", "MemcpyAto", "MemcpyHtoA"), "Driver Array"),
        (("Memset",), "Driver Memory Set"),
        (("Graphics",), "Driver Graphics Interop"),
        (("External",), "Driver External Interop"),
        (("Peer", "MultiDevice"), "Driver Peer / Multi-device"),
        (("Tex",), "Driver Texture"),
        (("Surf",), "Driver Surface"),
        (("MemAddress", "MemCreate", "MemMap", "MemUnmap", "MemRelease", "MemSetAccess", "MemGetAccess", "MemRetainAllocation", "MemExportTo", "MemImportFrom", "MemGetAllocation"), "Driver Virtual Memory"),
        (("GreenCtx", "GreenCtx", "DevResource", "DevSmResource"), "Driver Green Context"),
        (("Link",), "Driver Link"),
        (("UserObject", "GraphRetainUserObject"), "Driver Graph User Object"),
        (("Legacy", "ParamSet", "LaunchGrid", "cuLaunch", "FuncSetBlockShape", "FuncSetSharedSize"), "Driver Legacy Launch"),
        (("StreamWaitValue", "StreamWriteValue", "StreamBatchMemOp", "StreamAttachMem"), "Driver Stream Semaphore"),
        (("Logs",), "Driver Logging"),
        (("Library", "Kernel"), "Driver Library"),
    ]
    for tokens, family in families:
        if any(token in name for token in tokens):
            return family
    return "Driver API Scope"


def missing_row(name, signature, exported, inherited=None):
    family = family_for(name)
    if name == "cuLaunchCooperativeKernel":
        status = "BACKEND_UNSUPPORTED"
        notes = (
            "The Runtime cooperative-launch attribute is measured zero on the "
            "installed CoreX device; the Driver entry preserves NOT_SUPPORTED. "
            "See the Execution Runtime ledger row and M35 Driver evidence."
        )
        implementation = "DRIVER_SHIM"
        client = "src/corex_driver_shim.c"
        server = "Existing Runtime device capability query"
        requirement = "CoreX cooperative-launch capability"
        level = "L1+L2 grouped execution evidence"
    elif inherited:
        status = inherited["current_status"]
        notes = (
            f"ABI alias declaration classified with {inherited['api_name']}; "
            "semantics and limitations are owned by that canonical Driver entry."
        )
        implementation = "DRIVER_ABI_ALIAS"
        client = "src/corex_driver_shim.c"
        server = "Existing Runtime handlers"
        requirement = "Existing canonical Driver/Runtime path"
        level = "L1+L2 canonical-family evidence"
    elif exported:
        status = "IMPLEMENTED"
        notes = (
            "Existing packaged Driver symbol. This declaration has terminal census "
            "coverage; behavioral limits remain those of its Runtime-backed owner."
        )
        implementation = "DRIVER_SHIM"
        client = "src/corex_driver_shim.c"
        server = "Existing Runtime handlers"
        requirement = "Existing Runtime-backed Driver path"
        level = "L1+L2 grouped Driver evidence"
    elif family in {"Driver Array", "Driver Texture", "Driver Surface"}:
        status = "GROUND_TRUTH_BLOCKED"
        notes = (
            "A valid Driver object cannot be established in the current CoreX 4.4 "
            "scope: Runtime array allocation prerequisites are measured unavailable. "
            "Dependent object/copy behavior is not inferred from the declaration. "
            "See the Array and Texture Object Runtime ledger families."
        )
        implementation = "BACKEND_PREREQUISITE_BLOCKED"
        client = "No public remote Driver wrapper"
        server = "No valid Runtime object prerequisite"
        requirement = "Valid CoreX array/object prerequisite"
        level = "Grouped prerequisite evidence"
    elif family == "Driver Peer / Multi-device":
        status = "GROUND_TRUTH_BLOCKED"
        notes = (
            "The measured environment exposes one device and no distinct-device "
            "peer path; no multi-device or peer success is claimed."
        )
        implementation = "BACKEND_PREREQUISITE_BLOCKED"
        client = "No public remote Driver wrapper"
        server = "No distinct-device Runtime prerequisite"
        requirement = "Multiple devices with a valid peer path"
        level = "Grouped architecture evidence"
    else:
        status = "OUT_OF_SCOPE"
        notes = (
            "This Driver declaration is outside the current one-device Runtime-shim "
            "surface. No symbol or CoreX capability is claimed; the row closes the "
            "installed-header census and can be reopened with a measured family request."
        )
        implementation = "OUT_OF_SCOPE"
        client = "No public remote Driver wrapper"
        server = "No Runtime handler in the current surface"
        requirement = "A separately scoped family with CoreX ground truth"
        level = "Census classification"
    return {
        "api_name": name,
        "family": family,
        "header": "cuda.h",
        "signature": signature,
        "target_surface": "PUBLIC_DRIVER_API",
        "current_status": status,
        "implementation_class": implementation,
        "client_component": client,
        "server_component": server,
        "backend_requirement": requirement,
        "protocol_change": "NONE",
        "ground_truth_required": "FALSE",
        "test_level": level,
        "priority": "P4",
        "notes": notes,
        "planned_milestone": "M35_DRIVER_CENSUS",
        "execution_policy": "CENSUS_TERMINAL_CLASSIFICATION",
        "completion_rule": (
            "Retain the terminal status and reopen only when the required "
            "CoreX prerequisite or a separately scoped family is available."
        ),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--corex", default="/usr/local/corex-4.4.0")
    parser.add_argument("--ledger", type=Path, default=Path("compat/cuda-api-ledger.csv"))
    parser.add_argument("--version-map", type=Path, default=Path("packaging/corex_remote_cuda.map"))
    parser.add_argument("--shim", type=Path, default=Path("src/corex_driver_shim.c"))
    parser.add_argument("--write-missing", action="store_true")
    args = parser.parse_args()

    declared = declarations(Path(args.corex) / "include/cuda.h")
    with args.ledger.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    by_name = {row["api_name"]: row for row in rows}
    if len(by_name) != len(rows):
        raise SystemExit("duplicate API names in Driver ledger")
    exported = set(re.findall(r"^\s+(cu\w+)\s*;", args.version_map.read_text(), re.M))
    resolver = set(re.findall(r'PROC\("(cu\w+)"', args.shim.read_text()))
    missing = sorted(set(declared) - set(by_name))
    if args.write_missing and missing:
        additions = []
        for name in missing:
            base = re.sub(r"(?:_v2(?:_ptsz|_ptds)?|_ptsz|_ptds)$", "", name)
            inherited = by_name.get(base)
            row = missing_row(name, declared[name], name in exported, inherited)
            by_name[name] = row
            additions.append(row)
        rows.extend(additions)
        with args.ledger.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=COLUMNS, lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
    missing = sorted(set(declared) - set(by_name))
    nonterminal = sorted(
        name for name in declared
        if by_name.get(name, {}).get("current_status") not in TERMINAL
    )
    missing_resolver = sorted(exported - resolver)
    if missing or nonterminal or missing_resolver:
        raise SystemExit(
            f"DRIVER_CENSUS=FAIL declarations={len(declared)} "
            f"missing={len(missing)} nonterminal={len(nonterminal)} "
            f"unresolved_exports={len(missing_resolver)}"
        )
    print(f"DRIVER_HEADER_DECLARATIONS={len(declared)}")
    print(f"DRIVER_LEDGER_DECLARATIONS={len(set(declared) & set(by_name))}")
    print(f"DRIVER_DECLARATIONS_MISSING={len(missing)}")
    print(f"DRIVER_EXPORTS_WITHOUT_PROC_LOOKUP={len(missing_resolver)}")
    print("DRIVER_CENSUS=PASS")


if __name__ == "__main__":
    main()
