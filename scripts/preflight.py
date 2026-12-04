#!/usr/bin/env python3
"""Inspect the two project PCAPs and recover the SLTs present in their LLS packets."""

import csv
import gzip
import hashlib
import io
import json
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

BASE = "https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/"
SAMPLES = {
    "R01": ("T_ROUTE.pcap", "", 100_000_493),
    "M01": ("20180405_tr_mmt_60s.pcap", "mmt/", 59_647_608),
}
LLS_FILTER = "ip.dst == 224.0.23.60 && udp.dstport == 4937"
SLS_PROTOCOLS = {"1": "ROUTE", "2": "MMT"}
LOGS = Path("logs")


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True, check=False)
    if result.returncode:
        raise RuntimeError(f"{' '.join(args)} exited {result.returncode}\n{result.stderr}")
    return result.stdout


def local_name(tag):
    return tag.rsplit("}", 1)[-1]


def integer(attributes, field):
    value = attributes.get(field)
    return int(value) if value is not None else None


def slt_services(root):
    bsid = integer(root.attrib, "bsid")
    for service in root:
        if local_name(service.tag) != "Service":
            continue
        attrs = service.attrib
        yield {
            "bsid": bsid,
            "serviceId": integer(attrs, "serviceId"),
            "major": integer(attrs, "majorChannelNo"),
            "minor": integer(attrs, "minorChannelNo"),
            "name": attrs.get("shortServiceName"),
            "broadcastServiceSignaling": [
                {
                    "slsProtocolValue": integer(element.attrib, "slsProtocol"),
                    "slsProtocol": SLS_PROTOCOLS.get(element.get("slsProtocol")),
                    "destinationIp": element.get("slsDestinationIpAddress"),
                    "destinationPort": integer(element.attrib, "slsDestinationUdpPort"),
                    "sourceIp": element.get("slsSourceIpAddress"),
                }
                for element in service
                if local_name(element.tag) == "BroadcastSvcSignaling"
            ],
        }


def capture_checksum(filename):
    digest = hashlib.sha256()
    with filename.open("rb") as capture:
        for data in iter(lambda: capture.read(1024 * 1024), b""):
            digest.update(data)
    return digest.hexdigest()


def inspect(sample_id, sample):
    filename, url_path, expected_bytes = sample
    source = Path("samples", filename)
    byte_count = source.stat().st_size
    if byte_count != expected_bytes:
        raise ValueError(f"{source} has {byte_count} bytes, expected {expected_bytes}")

    stats = run("capinfos", "-T", "-B", "-m", "-E", "-c", "-s", "-u", str(source))
    profile = next(csv.DictReader(io.StringIO(stats)))
    (LOGS / f"{sample_id}.capinfos.csv").write_text(stats)
    conversations = run("tshark", "-n", "-r", str(source), "-q", "-z", "conv,udp")
    (LOGS / f"{sample_id}.udp.txt").write_text(conversations)
    truncated = run(
        "tshark", "-n", "-r", str(source), "-Y", "frame.cap_len < frame.len",
        "-T", "fields", "-e", "frame.number",
    ).splitlines()
    rows = run(
        "tshark", "-n", "-r", str(source), "-Y", LLS_FILTER,
        "-T", "fields", "-e", "frame.number", "-e", "frame.time_relative",
        "-e", "ip.src", "-e", "udp.payload",
    ).splitlines()
    table_headers = []
    services = {}
    seen_xml = set()
    seen_tables = set()
    lls_sources = set()
    slt_frame_count = 0
    for row in rows:
        frame, timestamp, ip, encoded = row.split("\t")
        raw = bytes.fromhex(encoded)
        lls_sources.add(ip)
        if len(raw) < 4 or raw[0] != 1:
            continue
        slt_frame_count += 1
        if raw in seen_tables:
            continue
        if raw[4:6] != b"\x1f\x8b":
            raise ValueError(f"{source} frame {frame}: unsupported SLT payload encoding")
        xml = gzip.decompress(raw[4:])
        root = ET.fromstring(xml)
        if local_name(root.tag) != "SLT":
            raise ValueError(f"{source} frame {frame}: unexpected XML root {root.tag}")
        seen_tables.add(raw)
        if xml not in seen_xml:
            xml_log = f"{sample_id}.slt.{len(seen_xml) + 1:02d}.xml"
            (LOGS / xml_log).write_bytes(xml)
            seen_xml.add(xml)
        table_headers.append({
            "firstFrame": int(frame),
            "captureTimeSeconds": float(timestamp),
            "groupId": raw[1],
            "groupCount": raw[2] + 1,
            "version": raw[3],
        })
        for service in slt_services(root):
            services[(service["bsid"], service["serviceId"])] = service

    digest = capture_checksum(source)
    (LOGS / f"{sample_id}.preflight.txt").write_text(
        stats + "\n" + conversations + "\n"
        + f"LLS source IPs: {', '.join(sorted(lls_sources))}\n"
        + f"LLS datagrams: {len(rows)}\nSLT datagrams: {slt_frame_count}\n"
        + f"Truncated frames: {len(truncated)}\nSHA-256: {digest}\n"
    )
    return {
        "id": sample_id,
        "file": filename,
        "url": BASE + url_path + filename,
        "bytes": byte_count,
        "sha256": digest,
        "captureStatistics": profile,
        "truncatedFrameCount": len(truncated),
        "llsFound": bool(rows),
        "llsPacketCount": len(rows),
        "sltPacketCount": slt_frame_count,
        "sltTables": table_headers,
        "services": list(services.values()),
        "drm": None,
        "videoCodec": None,
        "audioCodec": None,
        "firstFrameConfirmed": None,
    }


def main():
    LOGS.mkdir(exist_ok=True)
    manifest = {"samples": [inspect(sample_id, sample) for sample_id, sample in SAMPLES.items()]}
    output = Path("samples/manifest.json.partial")
    output.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
    output.replace("samples/manifest.json")
    sums = "".join(f"{item['sha256']}  {item['file']}\n" for item in manifest["samples"])
    sums_path = Path("samples/SHA256SUMS.partial")
    sums_path.write_text(sums)
    sums_path.replace("samples/SHA256SUMS")
    print(json.dumps(manifest, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
