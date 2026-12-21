# 06. Medical Standard Library ②: PACS · 3D View Rendering

> **Schedule** ([08](08-roadmap.md) 8.3, 8.12, 8.13)
> - **v1 (P3b)**: 6.1 data model, 6.2 C-ECHO·C-STORE SCP (radiology gateway), 6.6 coordinate systems (`Voxel`, `Lps`, `Ras`), 6.10 DIMSE trace
> - **Post-v1 (P4)**: 6.2 SCU (retrieving prior studies) and mini PACS (index, C-FIND·C-MOVE·C-GET SCP), 6.3 DICOMweb, 6.4 de-identification, 6.5 codec integration
> - **Outside v1 (phase TBD)**: MWL, MPPS, Storage Commitment
> - **Long-term roadmap (3D rendering, GUI foundation)**: 6.6 `World`·`Screen` coordinates, 6.7–6.9, remainder of 6.10 (hot reload, GPU trace, frame capture)

## 6.1 DICOM Data Model

The imaging-related operations reproducible in the prototype are LPS/RAS coordinate transformations, distance calculations, and tile jobs that partition and process integer arrays. The JPEG-LS frame decoding experiment was measured in a C++ comparison tool by varying job size and worker assignment. The loopback exercise written in Salus exchanges C-ECHO and uncompressed CT C-STORE using synthetic data, stores PS3.10 files, and queries and retrieves via Study Root C-FIND, C-MOVE, and C-GET ([DICOM exercise](../examples/dicom/README.md)). The DICOM file parser using a compile-time dictionary, production PACS services, and screen renderer belong to the product phases below. [Coordinate exercise](usage.md#aligning-ras-and-lps-to-compute-distance) · [Codec experiment conditions](prereg/thread-pool-jobs.md#jpeg-ls-frame-decoding-comparison)

```salus
import med.dicom.{Dataset, Tag, tag};

let ds = Dataset::read_file("CT.1.2.410.200001.1.dcm")?;   // Part 10; pixel data is lazy-loaded (mmap)

let name     = ds.get(tag::PatientName)?;      // Type: Phi<PersonName>? <- fixed by dictionary
let thick    = ds.get(tag::SliceThickness)?;   // Type: f64[mm]?         <- attaches unit to DS
let modality = ds.get(tag::Modality)?;         // Type: Modality?        <- open CS enum (includes Other)
let csa      = ds.get_private("SIEMENS CSA HEADER", 0x0029, 0x10)?;   // Private tag: locates block via creator
```

- **The dictionary** is generated as compile-time constants from the DICOM standard (PS3.6) XML. Because `tag::PatientName` has type `Tag<PN>`, for most tags **the tag itself determines the return type**. [CL-56] There are three exceptions:
  - **Multi-VR tags**: Tags such as Pixel Data (`OB`/`OW`) and Smallest Image Pixel Value (`US`/`SS`) are typed as `Tag<OneOf<US, SS>>`, and the actual VR is determined by Pixel Representation or the Transfer Syntax.
  - **Private tags and `UN`**: Locate the block via the private creator, then handle it as raw bytes and VR. Reading by element number alone risks reading another vendor's block.
  - **VR differing from the dictionary**: The VR in an actual file may differ from the dictionary. When reading, follow the file's VR and record the discrepancy in `ParseReport`.
- **CS Defined Terms** gain new values as the standard is revised. Therefore, they are modeled as open enums including `Other(String)` rather than closed enums.
- **Division of responsibility between `Result` and `T?`**: `Result` represents an error during value decoding, while `T?` in the return type represents absence of a value. `get()` returns `None` if the attribute is absent or empty. When distinguishing "empty" from "absent" is needed (as for Type 2 attributes), use `attr()`, which returns one of `Absent`, `Empty`, or `Value(T)`. [CL-56]
- **Attributes with defined units** (Slice Thickness, Pixel Spacing, etc.) are returned as unit types. Even in `mm`, the reference plane can differ. For example, Imager Pixel Spacing in projection radiography is measured at the detector plane and must not be used as patient size without magnification calibration. Accordingly, measurement APIs also take reference information such as Pixel Spacing Calibration Type.
- **Identifying attributes** (per PS3.15 Annex E) automatically become `Phi<...>`. Values used for comparison or hashing, such as identifiers, are returned as `#[phi]` newtypes by dedicated accessors. For example, `inst.patient_id()` returns `PatientId` and `inst.accession()` returns `AccessionNo`. The per-tag return-type table is generated alongside the dictionary. [CL-56]

### Character Sets

- Decoding follows Specific Character Set `(0008,0005)`. `ISO_IR 192` (UTF-8), `ISO 2022 IR 149` (KS X 1001 Korean), and others are supported, and the internal representation is unified as UTF-8.
- All three component groups of a `PN` value are handled: alphabetic, ideographic, and phonetic representations separated by `=` (e.g., `Hong^Gildong=<ideographic>=<phonetic>`).
- Some domestic devices omit or misconfigure Specific Character Set. Therefore, a default character set can be overridden per AE in configuration.
- KS X 1001 (`ISO 2022 IR 149`) covers 2,350 single 2-byte precomposed Hangul syllables. To exchange syllables outside that range (such as `U+D7A3`), `ISO_IR 192` (UTF-8) is recommended. Character set designations required after delimiters in legacy `PN` values and the two transfer syntaxes are cross-checked on synthetic files. [M1 Part 10 corpus](prereg/dicom-network.md#m1-synthetic-part-10-corpus)
- Decoding failure does not silently insert replacement characters; it is reported as an error. [CL-50]
- Corrupted patient names from domestic devices are addressed in a single place in the library. However, if the original character set metadata is missing or wrong, it cannot be resolved automatically without configuration.

### Mapping an IOD to a Struct

```salus
#[derive(DicomIod)]
#[iod(CtImage)]                                    // Generates required-module and Type 1/2 attribute checks
struct CtSlice {
    #[tag(SopInstanceUid)]          uid:      Uid;
    #[tag(ImagePositionPatient)]    position: Point3<Lps>;     // Received directly with coordinate-frame type
    #[tag(ImageOrientationPatient)] orient:   [Vec3<Lps>; 2];
    #[tag(PixelSpacing)]            spacing:  PixelSpacing;    // { row, col }: row spacing first, then column spacing
    rescale: Rescale;     // Slope, Intercept, Rescale Type, and IOD rules
    pixels:  PixelData;   // Stored sample type (i16/u16, etc.) depends on Pixel Representation and Bits Stored
}
```

- **Named fields**: Pixel Spacing is received as a `{ row, col }` struct rather than an unnamed array, preventing accidental swapping of the two axes for non-square pixels.
- **Output units**: In classic CT, if the first value of Image Type is `ORIGINAL`, the third value is other than `LOCALIZER`, and Multi-energy CT Acquisition is absent or `NO`, the output is `HU`. If the output is other than `HU` or multi-energy acquisition is `YES`, Rescale Type `(0028,1054)` is required. The unit of `RescaledValue` checks both the IOD conditions and the declaration. In the P3b classic CT linear path, bits outside Bits Stored are masked off and signedness is interpreted via Pixel Representation. The stored value is multiplied by Rescale Slope and added to Rescale Intercept, and any result where the `HU` conditions and declaration contradict each other is not emitted as `HU`. [CL-77] [DICOM PS3.3 C.8.2.1 Table C.8-3](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html)
- **Stored value type**: The CT Image module does not constrain Pixel Representation. Therefore, assuming unsigned 16-bit stored values fit in `i16` causes overflow.
- **HU and kind tags**: `HU` is an alias for UCUM `[hnsf'U]`. In UCUM, `[hnsf'U]` is a dimensionless unit of value 1, so dimension alone does not distinguish it from `%` or other dimensionless quantities. The goal is to distinguish clinical dimensionless quantities such as `HU`, `SUV`, and `Z_EFF` using kind tags so they cannot be mixed [CL-14]. Kind tags are a research topic; until they land, wrap them in newtypes (`Hu`, etc.) ([03](03-safety.md) 3.5).

## 6.2 PACS Network Services (DIMSE)

| Service | SCU (Requester) | SCP (Provider) |
|---|---|---|
| C-ECHO | `assoc.echo()` | Automatic |
| C-STORE | `assoc.store(&ds)` | `.on_store(handler)` |
| C-FIND | `assoc.find(Query::study()...)`: Stream | `.on_find(handler)` |
| C-MOVE / C-GET | `assoc.move_to(...)` / `assoc.get(...)`: Stream | `.on_move` / `.on_get` |
| MWL (Modality Worklist) | `assoc.worklist(...)` | `.on_worklist` |
| MPPS | `assoc.mpps_create(...)` / `mpps_set(...)` | `.on_mpps` |
| Storage Commitment | `assoc.commit(...)` | `.on_commit` |

### Mini PACS (SCP)

```salus
// doc: requires borrowck-2
module pacs.mini;

import std.net.Tls;
import med.pacs.{Scp, Query, sop, ts};
import med.pacs.store.{Archive, Index};

export async fn main() -> Result<void> {
    let archive = Archive::open("/data/dicom")?;
    let index   = Index::open("postgres://pacs@localhost/pacs")?;

    Scp::bind("0.0.0.0:11112", ae: "MINI_PACS", tls: Tls::from_env()?)?
        .accept(sop::STORAGE_ALL)                        // All Storage SOP classes
        .accept_transfer_syntaxes(ts::PREFERRED_LOSSLESS)
        .allow_callers(["CT01", "MR02", "VIEWER"])       // AE allowlist is a routing filter only; mTLS performs authentication
        .on_store(async |req| { // expect-error: E_BORROW
            let (inst, issues) = req.dataset().parse_lenient()?;   // Rejects only unparseable datasets
            archive.put(&inst).await?;                   // Idempotent keyed by SOP Instance UID
            index.insert(&inst, &issues).await?;         // Records standard deviations in index
        })
        .on_find(async |q: Query| index.search(&q))      // C-FIND: returns Stream<Dataset> // expect-error: E_BORROW
        .serve()
        .await
}
```

- **Preserving originals comes first during archival.** Images sent by real devices frequently contain standard violations. Rejecting them at archival time risks losing images. Therefore, only unparseable data is rejected; everything else is accepted and flagged. Strict validation happens at the point of use, such as in viewers and measurements.
- **An AE allowlist is not authentication.** The AE Title is self-declared by the caller in `A-ASSOCIATE-RQ` and can be spoofed. Authentication is handled by mTLS, binding the certificate subject to the AE Title. [CL-49]
- **Crashing between archival and indexing**: The original is written first and indexed afterward. If the process stops between the two, an unindexed original remains and cannot be found via C-FIND. On startup, unindexed originals are discovered and indexed [CL-74]. This is the same problem as the radiology gateway's job journal ([05](05-network-hl7.md) 5.8), and the detailed rules will be defined in P4.

### SCU: Retrieving Prior Studies

```salus
var assoc = Association::connect("pacs.hospital.local:11112",
                                 calling: "SALUS_VIEW", called: "HOSP_PACS",
                                 tls: Tls::from_env()?).await?;
// At STUDY level, query by Modalities in Study (optional key) rather than Modality.
// Because SCPs that do not support this key ignore the filter, re-filter after receipt; response order is unspecified
var studies = assoc.find(Query::study().patient_id(&pid).modalities_in_study(Modality::CT))
                   .collect().await?;
studies.retain(|s| s.modalities().contains(Modality::CT));
studies.sort_by(|a, b| b.study_datetime().cmp(&a.study_datetime()));   // Most recent study first
for st in studies.iter().take(3) {
    // C-GET requires negotiating Storage SOP Class SCP role; support varies across PACS servers
    assoc.get(st.study_uid()).for_each(|ds| cache.put(ds)).await?;
}
assoc.close().await?;   // Normal close (A-RELEASE); dropping without closing sends A-ABORT in destructor
```

## 6.3 DICOMweb

```salus
// User-facing apps use SMART App Launch tokens (server-to-server uses Backend Services; see 05 5.3)
let web = dicomweb::Client::connect("https://pacs.hospital.local/dicomweb", auth: launch.token())?;
let hits   = web.qido_studies().patient_id(&pid).send().await?;   // Queries matching studies via QIDO-RS.
let series = web.wado_series(&study_uid, &series_uid).await?;     // Fetches series instances via WADO-RS multipart response.
web.stow(&[ds1, ds2]).await?;                                      // Archives both datasets via STOW-RS.
```

A server can be configured to serve the same storage (`Archive`/`Index`) over both DIMSE and DICOMweb simultaneously.

## 6.4 De-identification

```salus
let pseudo = ds.deidentify(
    Profile::Basic                                          // PS3.15 Annex E Basic Profile
        .with(DeidOption::RetainLongitudinalModifiedDates)  // Shifts dates consistently to keep intervals (unlike Full Dates)
        .with(DeidOption::CleanPixelData)                   // Burned-in pixel PHI: auto-detection + human review
        .with(DeidOption::CleanRecognizableVisualFeatures), // Faces in head CT/MR
    &uid_map,                                               // Keeps UID remapping consistent across a study (re-identification key)
)?;                                                         // Type: Dataset<Pseudonymized>
```

- **Result types**: The applied profile and options are encoded in the result type.
  - If the re-identification key (`uid_map`, etc.) is retained, the type is `Dataset<Pseudonymized>`; if the key is destroyed, it is `Dataset<Anonymized>`.
  - Legally, pseudonymized data is pseudonymized personal information. It is therefore subject to obligations for separate storage, processing records, and prohibition of re-identification (Personal Information Protection Act, Article 28-2 et seq.).
  - Research export APIs accept only these two types, making it impossible to skip de-identification (typestate pattern). [CL-57]
- **Marking the Modified Dates option**: When this option is used, Longitudinal Temporal Information Modified `(0028,0303)` is populated and declared in the conformance statement.
- **Burned In Annotation `(0028,0301)`**: Because it is Type 3, it is frequently omitted.
  - If absent, it is treated as "unknown" and blocked just like `YES`. [CL-57]
  - Modalities where text is commonly burned into pixels, such as Ultrasound (US) and Secondary Capture (SC), must undergo pixel cleaning and human review.
  - No automated detection method alone has yet been reported to achieve complete accuracy (MIDI report).

## 6.5 Codecs and Safety

- **Supported Transfer Syntaxes**:
  - Implicit/Explicit VR Little Endian, Deflate
  - JPEG Baseline, JPEG Lossless, JPEG-LS, JPEG 2000, HTJ2K, RLE
- Image codecs have historically been a vulnerability-rich area. Accordingly, three principles are followed:
  - The default is to run vetted public codecs (SOUP) inside a **separate-process sandbox**, isolating decoder errors and crashes from the main process. The scope of file, network, and other access restrictions depends on the platform sandbox and deployment permission configuration [CL-75].
  - Re-implementing codecs in safe Salus is a long-term goal. Large codecs such as JPEG 2000 carry a heavy burden of conformance testing and performance verification.
  - All codecs are continuously fuzzed in CI.

## 6.6 3D View Rendering: Coordinate Systems as Types

```salus
import med.geometry.{Lps, Ras};
// Lps is DICOM's Left-Posterior-Superior coordinate system and Ras is NIfTI/Slicer's Right-Anterior-Superior (mm).
// Additional spatial markers needed for this example are declared locally.
struct Voxel;    // (i, j, k) index space
struct World;    // Rendering world
struct Screen;   // Screen pixels

let p: Point3<Lps> = slice.position;
let q: Point3<Ras> = nifti.origin;
let d = p.distance(q);                           // ❌ Error: cannot mix Point3<Lps> and Point3<Ras> [CL-11] // expect-error: E_SPACE
let q_lps = Affine::<Ras, Lps>::flip_xy() * q;   // ✅ Explicit coordinate-frame transform
let d = p.distance(q_lps);                       // Distance between two points in LPS frame, in f64[mm].
```

`Volume` holds `voxel_to_patient: Affine<Voxel, Lps>`. This matrix is computed **in a single place in the standard library** from IOP, IPP, and Pixel Spacing, preventing left/right or top/bottom flips caused by each application re-implementing the same calculation.

## 6.7 Volume Construction and Validation

```salus
// doc: roadmap(3D 렌더링, "Uses volume construction API", Codex)
let (vol, report) = Volume::from_series(&instances, VolumeOptions {
    spacing_tolerance: 0.01[mm], // Slice-spacing tolerance is also passed with length units.
    gantry_tilt: TiltPolicy::Resample,           // Tilted acquisitions are handled explicitly
    ..VolumeOptions::default()
})?;
```

The following items are checked. Failure returns `Err`, while anomalies within tolerance are recorded in `report.warnings`. [CL-58]

- **Slice ordering**: Slices are sorted by **projecting IPP onto the slice normal**, not by Instance Number.
- **Spacing**: Checks whether spacing is uniform and whether any slices are missing or duplicated.
- **Geometric consistency**: Orientation (IOP), dimensions, pixel spacing, Frame of Reference UID, Pixel Representation, and Bits Stored must match across all slices. Positioning images (`LOCALIZER`) are excluded.
- **Special acquisitions**:
  - Gantry tilt (shear)
  - Multi-frame (Functional Groups in Enhanced CT/MR)
  - 4D (temporal axis) series separation
- **Modality LUT**: The linear path computes `stored_value * Rescale Slope + Rescale Intercept`. When a Modality LUT Sequence is used, the table is applied. CT unit determination follows the rules in 6.1. [DICOM PS3.3 C.11.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.11.html) · [G3b CT HU comparison proposal](prereg/g3b-ct-hu.md)
- **No silent interpolation**: Missing slices are **never silently interpolated.** Interpolation occurs only when explicitly requested by the caller. [CL-58]

## 6.8 View and Rendering Capabilities

| Feature | API |
|---|---|
| 2D stack | `StackView` |
| MPR (axial, sagittal, coronal, oblique), crosshair sync | `MprView` + `Cursor3D` |
| Slab (MIP / MinIP / AvgIP) | `.slab(10.0[mm], Slab::Mip)` |
| Volume rendering (raycasting, transfer function, lighting, clipping) | `VolumeView` + `TransferFn` |
| Surface rendering (marching cubes) | `Surface::isosurface(&vol, 300.0[HU])` |
| Fusion (PET/CT), SEG·RTSTRUCT overlay | `FusionView`, `.overlay(seg)` |
| Measurement (distance, angle, ROI statistics) | `measure::*` (deterministic CPU path) |
| Display pipeline | Modality LUT → VOI LUT (Window/Level presets) → Presentation LUT → P-Value output. GSDF (PS3.14) is handled by a calibrated display |

### Separating Measurement from Display

GPU rendering results can vary in floating-point values depending on drivers and hardware. Therefore, responsibilities are separated:

- **Diagnostic measurements** (distance, HU, ROI mean, SUV) are computed solely on the deterministic CPU path (`measure::*`). [CL-68]
- **GPU-produced pixels** have the display-only type `Displayed`. Passing this value to a measurement API produces a type error [CL-33].

```salus
// doc: roadmap(3D 렌더링, "Contrasts Displayed pixels and measurement inputs", Codex)
let v             = measure::sample(&vol, cursor.position());  // ✅ Deterministic; unit fixed by Rescale Type (RescaledValue)
let px: Displayed = view.pick(mouse);                          // Display pixel shown on screen
let bad = measure::roi_mean(&px);                              // ❌ Error: Displayed cannot be a measurement input // expect-error: E_TYPE
```

- When volume construction warnings exist, measurements are tagged and the warnings are displayed on screen. Warnings left only in logs are not seen by the reader.
- The goal is to display patient identifying information and orientation markers (R/L, A/P, S/I) on every panel so wrong-patient errors or left/right confusion can be caught visually. With the current API, omitting the display call still compiles; how to make it impossible to turn off (such as a patient-context typestate) will be decided when starting the GUI foundation ([08](08-roadmap.md) 8.14).

A complete example is in [examples/viewer_4panel.sal](../examples/viewer_4panel.sal), demonstrating 3-plane MPR, a 3D view, and crosshair synchronization.

## 6.9 Rendering Backend and Shaders

- **Backend**: The graphics API is unified on WebGPU. On desktop, a vetted WebGPU implementation (Dawn or wgpu) is brought in as SOUP to run over Vulkan, Metal, and Direct3D 12, keeping scope far smaller than building four backends from scratch.
- **Web target**: Building to `wasm32` + WebGPU aims to produce a **web viewer from the same codebase**—a zero-footprint viewer requiring no installation. This is not guaranteed until the UI execution model (such as the browser main thread) is settled. Note that browser output does not guarantee GSDF calibration or high-bit grayscale; thus the web viewer is for reference and review, and primary diagnosis requires separate evidence of display calibration.
- **Shaders**:
  - Phase 1: Embed WGSL directly in source.
  - Phase 2: Translate a Salus subset marked `#[shader]` (no recursion or dynamic allocation) to WGSL. Translation to platform-specific shaders (SPIR-V/MSL/HLSL) is handled by the WebGPU implementation.
- **Existing assets**: VTK and ITK are wrapped via a C ABI shim. `import cpp` is a long-term roadmap item ([08](08-roadmap.md) 8.13). The `unsafe` isolation rules of [03](03-safety.md) apply.
- **Embedding**: The goal is to embed views in Qt widgets, native windows, and web canvases. Because the three have different event-loop owners, which ones to support will be decided via a technology-selection comparison table for the GUI foundation ([08](08-roadmap.md) 8.14).

## 6.10 What Is Visible in the Interpreter

- **Hot reload**: Transfer functions, presets, and shaders can be edited in a running viewer. Changing color or opacity curves takes effect on the next frame. Transfer functions are treated as data (LUTs, control points) rather than code, because calling back into the interpreter on every raycasting sample would invoke it tens of millions of times per frame and make real-time rendering impossible.
- **GPU trace**: `--trace=gpu` shows frame time, per-pass time, texture upload volume, and GPU memory usage.
- **Frame capture**: Integrates with RenderDoc. Event breakpoints such as "capture when frame time exceeds 33 ms" can be set. Captures can contain patient images and on-screen text verbatim; pseudonym substitution used for message logs cannot protect these pixels. Therefore, the same rules as raw byte dumps apply: off by default, enabled only with explicit approval, encrypted at rest with a retention period, and capture events are audited. GPU debugging defaults to synthetic or de-identified data. [CL-66]
- **DIMSE trace**: Shows `A-ASSOCIATE` negotiation results (accepted presentation contexts and transfer syntaxes), DIMSE commands, and status codes.

## Summary: Coordinate Frames & Volume Invariants

![Type-Safe Patient Coordinate Systems: Point3<Lps> vs Point3<Ras>](images/diagrams/pacs-lps-ras.svg)

| Domain Primitive | Type / Operation | Safety Invariant |
|---|---|---|
| Patient Coordinates | `Point3<Lps>` vs. `Point3<Ras>` | Mixing frames is a compile error (`E_SPACE`); requires explicit `Affine::<Ras, Lps>::flip_xy()` [CL-11] |
| CT Stored Value & HU | Linear Modality LUT (`Rescale Slope/Intercept`) | Preserves units; deterministic CPU computation (`measure::*`) isolated from GPU `Displayed` pixels [CL-33][CL-68] |
| Volume Construction | `Volume::from_series` (`IPP` projection sort) | Checks uniform spacing, IOP/UID consistency, and gantry tilt; never silently interpolates missing slices [CL-58] |

---
> **Language**: **English** | [한국어](06-pacs-3d.ko.md)
