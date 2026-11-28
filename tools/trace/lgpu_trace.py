#!/usr/bin/env python3
"""LGPU packet-trace container (.lgpu), format version 0.

A trace is a ZIP file with suffix .lgpu:

    manifest.json          {format_version, created_by, created_utc,
                            recorded_at, params, notes}
    memory/regions.json    [{id, name, addr, size, blob}]
    memory/blobs/<id>.bin  the region bytes
    packets.jsonl          one JSON object per line: {seq, op, ...}
    shaders/<name>         shader binaries / SPIR-V, when present

A packet trace + the initial memory image + the shader binaries fully
determine a run (plan section 1); this container is the integration
contract between the SW stack and the FL/CL/RTL models (plan S0-4).

Library use:

    write_trace(path, manifest_extra, regions, packets, shaders)
        regions: [{name, addr, data(bytes)}]   (id/blob assigned here)
        packets: [{op, ...}]                   (seq assigned here)
        shaders: {name: bytes}
    trace = read_trace(path)   -> Trace with .manifest, .regions
        (each with .data loaded), .packets, .shaders, .region(name)
    trace.validate()           -> list of problems ([] == valid)

CLI:

    python3 lgpu_trace.py inspect <file.lgpu>
"""

import importlib.util
import json
import os
import sys
import zipfile
from datetime import datetime, timezone

FORMAT_VERSION = 0


def _params_snapshot():
    """Snapshot of model/common/params.py, embedded in every manifest.
    Falls back to the same default values if params.py is not
    importable (e.g. this file copied out of the repo)."""
    here = os.path.dirname(os.path.abspath(__file__))
    params_py = os.path.join(here, "..", "..", "model", "common", "params.py")
    try:
        spec = importlib.util.spec_from_file_location("lgpu_params", params_py)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.DEFAULT.as_dict()
    except Exception:
        return {
            "SLICES": 5, "CORES_PER_SLICE": 4, "XVES_PER_CORE": 8,
            "SAMPLERS_PER_CORE": 8, "WARP_WIDTH": 32, "PHYS_SIMD_WIDTH": 16,
            "SLM_PER_CORE_KB": 256, "TEX_CACHE_PER_CORE_KB": 32,
            "TILE_SIZE": 64, "TILE_SRAM_COLOR_KB": 512,
            "TILE_SRAM_DEPTH_KB": 128, "MSAA_MAX": 4, "L2_MB": 18,
            "DRAM_BW_GBS_TOTAL": 456,
        }


def write_trace(path, manifest_extra=None, regions=(), packets=(), shaders=None):
    manifest = {
        "format_version": FORMAT_VERSION,
        "created_by": "lgpu_trace.py",
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "recorded_at": "driver",  # recorders override (v0: "app-boundary")
        "params": _params_snapshot(),
        "notes": [],
    }
    if manifest_extra:
        manifest.update(manifest_extra)

    region_meta = []
    for i, region in enumerate(regions):
        rid = region.get("id", f"r{i}")
        data = region["data"]
        region_meta.append({
            "id": rid,
            "name": region["name"],
            "addr": region.get("addr", 0),
            "size": len(data),
            "blob": f"memory/blobs/{rid}.bin",
        })

    packet_lines = []
    for seq, packet in enumerate(packets):
        record = dict(packet)
        record["seq"] = seq
        packet_lines.append(json.dumps(record))

    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", json.dumps(manifest, indent=2))
        z.writestr("memory/regions.json", json.dumps(region_meta, indent=2))
        for meta, region in zip(region_meta, regions):
            z.writestr(meta["blob"], region["data"])
        z.writestr("packets.jsonl", "\n".join(packet_lines) + "\n")
        for name, blob in (shaders or {}).items():
            z.writestr(f"shaders/{name}", blob)
    return path


class Trace:
    def __init__(self, path, manifest, regions, packets, shaders):
        self.path = path
        self.manifest = manifest
        self.regions = regions      # list of dicts, "data" loaded
        self.packets = packets      # list of dicts
        self.shaders = shaders      # name -> bytes

    def region(self, name):
        for region in self.regions:
            if region["name"] == name:
                return region
        return None

    def validate(self):
        """Internal consistency: region sizes match their blobs, packet
        seq is 0..n-1 contiguous. Returns a list of problems."""
        problems = []
        if self.manifest.get("format_version") != FORMAT_VERSION:
            problems.append(
                f"format_version {self.manifest.get('format_version')} "
                f"!= {FORMAT_VERSION}")
        ids = set()
        for region in self.regions:
            if region["id"] in ids:
                problems.append(f"duplicate region id {region['id']}")
            ids.add(region["id"])
            if region["size"] != len(region["data"]):
                problems.append(
                    f"region {region['name']}: size {region['size']} "
                    f"!= blob bytes {len(region['data'])}")
        for i, packet in enumerate(self.packets):
            if packet.get("seq") != i:
                problems.append(
                    f"packet seq gap at line {i}: seq={packet.get('seq')}")
                break
        return problems


def read_trace(path):
    with zipfile.ZipFile(path) as z:
        names = set(z.namelist())
        manifest = json.loads(z.read("manifest.json"))
        region_meta = json.loads(z.read("memory/regions.json"))
        regions = []
        for meta in region_meta:
            region = dict(meta)
            region["data"] = z.read(meta["blob"])
            regions.append(region)
        packets = []
        if "packets.jsonl" in names:
            text = z.read("packets.jsonl").decode("utf-8")
            packets = [json.loads(line) for line in text.splitlines()
                       if line.strip()]
        shaders = {}
        for name in names:
            if name.startswith("shaders/") and not name.endswith("/"):
                shaders[name[len("shaders/"):]] = z.read(name)
    return Trace(path, manifest, regions, packets, shaders)


def inspect(path):
    trace = read_trace(path)
    manifest = trace.manifest
    print(f"trace: {path}")
    print(f"  format_version: {manifest.get('format_version')}")
    print(f"  created_by:     {manifest.get('created_by')}")
    print(f"  created_utc:    {manifest.get('created_utc')}")
    print(f"  recorded_at:    {manifest.get('recorded_at')}")
    for note in manifest.get("notes", []):
        print(f"  note: {note}")
    print(f"  regions ({len(trace.regions)}):")
    for region in trace.regions:
        print(f"    {region['name']:<24} addr=0x{region['addr']:x} "
              f"size={region['size']}")
    counts = {}
    for packet in trace.packets:
        counts[packet.get("op", "?")] = counts.get(packet.get("op", "?"), 0) + 1
    print(f"  packets ({len(trace.packets)}):")
    for op in sorted(counts):
        print(f"    {op:<24} x{counts[op]}")
    print(f"  shaders: {sorted(trace.shaders) or 'none'}")
    problems = trace.validate()
    print(f"  validate: {'OK' if not problems else 'INVALID: ' + '; '.join(problems)}")
    return 0 if not problems else 1


def main(argv):
    if len(argv) == 3 and argv[1] == "inspect":
        return inspect(argv[2])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
