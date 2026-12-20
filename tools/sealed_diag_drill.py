#!/usr/bin/env python3
"""Simulated field-failure sealed diagnostics drill (#69 / G4 item 5).

Exercises default-off consent gating, ops/diag PHI rejection, Monocypher AEAD
sealing and unsealing against the native `salus` CLI, wrong-key/tamper
rejection, retention TTL expiry, and tamper-evident audit logging.
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import net_audit_policy  # noqa: E402

DRILL_ID = "G4-SEALED-DRILL-2026-001"
DEFAULT_SALUS = ROOT / "compiler/prototype/build/salus"


def _run_salus(salus_path: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(salus_path), *args],
        text=True,
        capture_output=True,
        check=False,
    )


def run_field_failure_drill(salus_path: Path | None = None) -> dict[str, Any]:
    binary = Path(salus_path) if salus_path is not None else DEFAULT_SALUS
    if not binary.is_file():
        raise FileNotFoundError(f"E_DRILL_BINARY: salus binary not found at {binary}")

    consent_id = "DRILL-G4-05"
    key_text = "g4-field-failure-drill-key-2026"
    diag_payload = "crash_sig=0xdeadbeef frame=0 subsystem=mllp_rx latency_ms=4\n"

    with tempfile.TemporaryDirectory(prefix="salus-sealed-drill-") as tmp:
        td = Path(tmp)
        raw_diag = td / "field-crash-diag.log"
        raw_diag.write_text(diag_payload, encoding="utf-8")
        raw_phi = td / "field-crash-phi.log"
        raw_phi.write_text("event=admit PHI:SYN-KIM-1985 msh10=MSG001\n", encoding="utf-8")

        denied_bundle = td / "denied.saldiag"
        ops_phi_bundle = td / "ops-phi.saldiag"
        diag_phi_bundle = td / "diag-phi.saldiag"
        audit_phi_bundle = td / "audit-phi.saldiag"
        sealed_bundle = td / "diag.saldiag"

        key_file = td / "seal.key"
        key_file.write_text(key_text + "\n", encoding="utf-8")
        key_file.chmod(0o600)

        # 1. Default-off / consent gating: whitespace consent must fail closed with no bundle.
        r_no_consent = _run_salus(
            binary,
            "seal",
            "--consent",
            "   ",
            "--key-file",
            str(key_file),
            "-o",
            str(denied_bundle),
            str(raw_diag),
        )
        consent_denied = r_no_consent.returncode == 1 and not denied_bundle.exists()
        if not consent_denied:
            raise AssertionError(
                f"consent gating failed: rc={r_no_consent.returncode}, exists={denied_bundle.exists()}"
            )

        # 2. Channel PHI isolation (CL-04 / CL-10): ops and diag reject PHI; audit allows with consent.
        r_ops_phi = _run_salus(
            binary,
            "seal",
            "--consent",
            consent_id,
            "--channel",
            "ops",
            "--key-file",
            str(key_file),
            "-o",
            str(ops_phi_bundle),
            str(raw_phi),
        )
        r_diag_phi = _run_salus(
            binary,
            "seal",
            "--consent",
            consent_id,
            "--channel",
            "diag",
            "--key-file",
            str(key_file),
            "-o",
            str(diag_phi_bundle),
            str(raw_phi),
        )
        r_audit_phi = _run_salus(
            binary,
            "seal",
            "--consent",
            consent_id,
            "--channel",
            "audit",
            "--key-file",
            str(key_file),
            "-o",
            str(audit_phi_bundle),
            str(raw_phi),
        )
        phi_blocked = (
            r_ops_phi.returncode == 1
            and "[E_PHI]" in r_ops_phi.stderr
            and not ops_phi_bundle.exists()
            and r_diag_phi.returncode == 1
            and "[E_PHI]" in r_diag_phi.stderr
            and not diag_phi_bundle.exists()
        )
        audit_permitted = r_audit_phi.returncode == 0 and audit_phi_bundle.is_file()
        if not phi_blocked or not audit_permitted:
            raise AssertionError("channel PHI isolation check failed during field drill")

        # 3. Authenticated sealing on diag channel with deterministic timestamp & 0600 file mode.
        fixed_now = 1766000000
        r_seal = _run_salus(
            binary,
            "seal",
            "--consent",
            consent_id,
            "--retention",
            "14",
            "--now-unix",
            str(fixed_now),
            "--channel",
            "diag",
            "--key-file",
            str(key_file),
            "-o",
            str(sealed_bundle),
            str(raw_diag),
        )
        if r_seal.returncode != 0 or not sealed_bundle.is_file():
            raise AssertionError(f"salus seal failed: {r_seal.stderr}")
        if (sealed_bundle.stat().st_mode & 0o777) != 0o600:
            raise AssertionError("sealed bundle must have 0600 file mode")
        seal_meta = json.loads(r_seal.stdout)
        sealed_bytes = sealed_bundle.read_bytes()
        r_meta_only = _run_salus(
            binary,
            "unseal",
            "--key-file",
            str(key_file),
            "--now-unix",
            str(fixed_now + 60),
            "--meta-only",
            str(sealed_bundle),
        )
        if r_meta_only.returncode != 0:
            raise AssertionError(f"salus unseal --meta-only failed: {r_meta_only.stderr}")
        unseal_meta = json.loads(r_meta_only.stdout)
        ciphertext_hides_plaintext = (
            b"crash_sig=0xdeadbeef" not in sealed_bytes
            and b"subsystem=mllp_rx" not in sealed_bytes
            and b"input_digest" not in sealed_bytes
            and sealed_bytes.startswith(b"SALDIAG3")
            and seal_meta.get("schema") == "salus.sealed_diag.v3"
            and seal_meta.get("kdf") == {"alg": "argon2id", "m_kib": 19456, "t": 3, "p": 1}
            and seal_meta.get("consent") == consent_id
            and seal_meta.get("retention_days") == 14
            and seal_meta.get("channel") == "diag"
            and unseal_meta == seal_meta
        )
        if not ciphertext_hides_plaintext:
            raise AssertionError("sealed bundle metadata or confidentiality check failed")

        # 4. Authorized recovery, TTL expiry on native CLI, excess cap, wrong-key & tamper rejection.
        r_unseal = _run_salus(
            binary, "unseal", "--key-file", str(key_file), "--now-unix", str(fixed_now + 86400), str(sealed_bundle)
        )
        recovery_exact_match = r_unseal.returncode == 0 and r_unseal.stdout == diag_payload

        expired_now = fixed_now + 15 * 86400
        r_expired = _run_salus(
            binary, "unseal", "--key-file", str(key_file), "--now-unix", str(expired_now), str(sealed_bundle)
        )
        native_ttl_expired = r_expired.returncode == 1 and "[E_SEALED_EXPIRED]" in r_expired.stderr

        excess_bundle = td / "excess.saldiag"
        r_excess = _run_salus(
            binary,
            "seal",
            "--consent",
            consent_id,
            "--retention",
            "91",
            "--key-file",
            str(key_file),
            "-o",
            str(excess_bundle),
            str(raw_diag),
        )
        native_ttl_capped = r_excess.returncode == 1 and "[E_SEALED_TTL]" in r_excess.stderr and not excess_bundle.exists()

        wrong_key_file = td / "wrong.key"
        wrong_key_file.write_text("wrong-drill-key\n", encoding="utf-8")
        r_wrong = _run_salus(binary, "unseal", "--key-file", str(wrong_key_file), str(sealed_bundle))
        wrong_key_rejected = r_wrong.returncode == 1 and "authentication failed" in r_wrong.stderr

        tampered = bytearray(sealed_bytes)
        tampered[-1] ^= 0xFF
        sealed_bundle.write_bytes(bytes(tampered))
        r_tamper = _run_salus(binary, "unseal", "--key-file", str(key_file), str(sealed_bundle))
        tamper_rejected = r_tamper.returncode == 1 and "authentication failed" in r_tamper.stderr

        if not (recovery_exact_match and wrong_key_rejected and tamper_rejected):
            raise AssertionError("authorized recovery or tamper/key failure detection failed")
        if not (native_ttl_expired and native_ttl_capped):
            raise AssertionError("native CLI retention TTL bounds or expiration check failed")

        # 5. Native CLI retention TTL bounds check (1..=90 days, Argon2id + XChaCha20-Poly1305).
        ttl_bundle = td / "ttl-window.saldiag"
        r_ttl_seal = _run_salus(
            binary,
            "seal",
            "--consent",
            "DRILL-TTL-NATIVE",
            "--retention",
            "14",
            "--now-unix",
            str(fixed_now),
            "--channel",
            "diag",
            "--key-file",
            str(key_file),
            "-o",
            str(ttl_bundle),
            str(raw_diag),
        )
        ttl_meta = json.loads(r_ttl_seal.stdout) if r_ttl_seal.returncode == 0 else {}
        r_ttl_open = _run_salus(
            binary,
            "unseal",
            "--key-file",
            str(key_file),
            "--now-unix",
            str(fixed_now + 10 * 86400),
            str(ttl_bundle),
        )
        opened_in_window = (
            r_ttl_seal.returncode == 0
            and ttl_meta.get("schema") == "salus.sealed_diag.v3"
            and r_ttl_open.returncode == 0
            and r_ttl_open.stdout == diag_payload
        )
        r_ttl_expired = _run_salus(
            binary,
            "unseal",
            "--key-file",
            str(key_file),
            "--now-unix",
            str(fixed_now + 15 * 86400),
            str(ttl_bundle),
        )
        expired_rejected = r_ttl_expired.returncode == 1 and "E_SEALED_EXPIRED" in r_ttl_expired.stderr

        zero_ttl_bundle = td / "zero-ttl.saldiag"
        r_zero_ttl = _run_salus(
            binary,
            "seal",
            "--consent",
            "DRILL-TTL-NATIVE",
            "--retention",
            "0",
            "--now-unix",
            str(fixed_now),
            "--channel",
            "diag",
            "--key-file",
            str(key_file),
            "-o",
            str(zero_ttl_bundle),
            str(raw_diag),
        )
        excess_ttl_rejected = (
            native_ttl_capped
            and r_zero_ttl.returncode == 1
            and "E_SEALED_TTL" in r_zero_ttl.stderr
            and not zero_ttl_bundle.exists()
        )

    retention_ttl_enforced = native_ttl_expired and native_ttl_capped and opened_in_window and expired_rejected and excess_ttl_rejected
    if not retention_ttl_enforced:
        raise AssertionError("retention TTL window/expiry enforcement failed")

    # 6. Tamper-evident hash-chained security audit trail.
    bus = net_audit_policy.SeparatedTelemetryBus()
    bus.security.append("kcenon", "SEALED_DRILL_CONSENT_DENIED", DRILL_ID)
    bus.security.append("kcenon", "SEALED_DRILL_PHI_BLOCKED", f"{consent_id}:ops,diag")
    bus.security.append("kcenon", "SEALED_DRILL_CAPTURED", f"{consent_id}:{seal_meta['seal_tag']}")
    bus.security.append("kcenon", "SEALED_DRILL_RECOVERED", consent_id)
    bus.security.append("kcenon", "SEALED_DRILL_TAMPER_REJECTED", consent_id)
    bus.security.append("kcenon", "SEALED_DRILL_TTL_ENFORCED", "retention_days=14")

    return {
        "status": "pass",
        "drill_id": DRILL_ID,
        "salus_cli_verified": True,
        "consent_denied_without_approval": consent_denied,
        "phi_blocked_on_ops_and_diag": phi_blocked,
        "audit_channel_permitted_with_consent": audit_permitted,
        "ciphertext_hides_plaintext": ciphertext_hides_plaintext,
        "recovery_exact_match": recovery_exact_match,
        "wrong_key_rejected": wrong_key_rejected,
        "tamper_rejected": tamper_rejected,
        "retention_ttl_enforced": retention_ttl_enforced,
        "audit_chain_valid": bus.security.verify_integrity(),
        "audit_events": len(bus.security.records),
        "soup_inventory": "spec/soup-inventory.md",
        "internal_record": "docs/prereg/g4-decision-package.md",
        "completed_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, default=DEFAULT_SALUS, help="Path to salus compiler binary")
    parser.add_argument("--report-json", type=Path, default=None, help="Optional JSON report output path")
    args = parser.parse_args(argv)

    result = run_field_failure_drill(args.salus)
    rendered = json.dumps(result, indent=2, sort_keys=True)
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(rendered + "\n", encoding="utf-8")
    print(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
