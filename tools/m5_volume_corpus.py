#!/usr/bin/env python3
"""#28: M5 minimal synthetic CT slice volume corpus and geometry validator.

Validates IPP (Image Position Patient) sorting, slice spacing tolerance, gantry tilt,
and missing-slice detection (docs/06-pacs-3d.md §6.7).
"""

from dataclasses import dataclass


@dataclass(frozen=True)
class CtSlice:
    instance_number: int
    ipp_z_mm: float
    gantry_tilt_deg: float = 0.0


def validate_volume_series(
    slices: list[CtSlice],
    expected_spacing_mm: float = 1.0,
    spacing_tol_mm: float = 0.1,
    max_tilt_deg: float = 0.5,
) -> list[str]:
    """Sorts by IPP z-coordinate and reports tilt, spacing deviation, or missing slices."""
    errors: list[str] = []
    if len(slices) < 3:
        return ["E_VOL_TOO_FEW: volume reconstruction requires at least 3 slices"]

    ordered = sorted(slices, key=lambda s: s.ipp_z_mm)
    for s in ordered:
        if abs(s.gantry_tilt_deg) > max_tilt_deg:
            errors.append(
                f"E_VOL_GANTRY_TILT: instance {s.instance_number} gantry tilt {s.gantry_tilt_deg} deg exceeds {max_tilt_deg}"
            )

    for prev, cur in zip(ordered, ordered[1:]):
        dz = cur.ipp_z_mm - prev.ipp_z_mm
        if dz <= 0.0:
            errors.append(f"E_VOL_DUP_IPP: duplicate IPP z={cur.ipp_z_mm} mm")
        elif abs(dz - expected_spacing_mm) > spacing_tol_mm:
            if dz > expected_spacing_mm * 1.5:
                errors.append(f"E_VOL_MISSING_SLICE: gap {dz:.2f} mm between z={prev.ipp_z_mm} and z={cur.ipp_z_mm}")
            else:
                errors.append(
                    f"E_VOL_SPACING: spacing {dz:.2f} mm deviates from {expected_spacing_mm:.2f} +/- {spacing_tol_mm:.2f} mm"
                )
    return errors
