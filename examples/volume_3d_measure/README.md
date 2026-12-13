# 3D Volume Construction & Measurement Acceptance Example

> **Language**: **English** | [한국어](README.ko.md)

Issue `#80` (`v1.2` candidate) evaluation project for 3D clinical volume
construction, slice geometry hazard checks, explicit `Point3<Lps>`/`Point3<Ras>`
coordinate transforms, and 3D distance/volume measurements (`<= 0.1 mm`
acceptance tolerance).

## Modules

- `vol/geometry.sal`: Monotonic IPP ordering (`REQ-VOL-IPP-ORDER`), uniform
  slice spacing (`RC-VOL-SPACING`), gantry tilt gate (`RC-VOL-GANTRY-TILT`),
  explicit `Affine::<Lps, Ras>::flip_xy()` (`RC-VOL-FRAME-EXPLICIT`), 3D
  Euclidean distance in `f64[mm]`, and lesion voxel volume in `f64[mL]`.
- `main.sal`: Deterministic harness covering 6 scenarios identically across
  AST, MIR, and LLVM native engines.

## Commands

```sh
compiler/prototype/build/salus run examples/volume_3d_measure/main.sal
compiler/prototype/build/salus verify examples/volume_3d_measure/volume_3d_measure.salproj
python3 -IB tests/prototype/test_volume_3d_acceptance.py
```
