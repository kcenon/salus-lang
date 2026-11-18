//! Ordinary Rust baseline for the Salus language experiment.
//!
//! This crate shows what idiomatic, stable Rust (plus the `uom` crate) can do
//! for three safety properties:
//!
//! 1. **Units of measure** — via the re-exported [`uom`] crate.
//! 2. **Coordinate frames** — via [`Point3`] tagged with a [`Frame`] marker
//!    ([`Lps`] or [`Ras`]).
//! 3. **Protected health information (PHI)** — via the opaque [`PatientId`]
//!    type, which cannot be passed to [`log_info`].
//!
//! # Mass arithmetic
//!
//! Same-dimension quantities add:
//!
//! ```
//! use salus_comparison::uom::si::f64::Mass;
//! use salus_comparison::uom::si::mass::{gram, milligram};
//!
//! let total = Mass::new::<milligram>(250.0) + Mass::new::<milligram>(750.0);
//! assert!((total.get::<gram>() - 1.0).abs() < 1e-9);
//! ```
//!
//! Adding a mass to a time is rejected at compile time:
//!
//! ```compile_fail
//! use salus_comparison::uom::si::f64::{Mass, Time};
//! use salus_comparison::uom::si::mass::milligram;
//! use salus_comparison::uom::si::time::second;
//!
//! let _nonsense = Mass::new::<milligram>(250.0) + Time::new::<second>(1.0);
//! ```
//!
//! # Coordinate frames
//!
//! Distances are only defined between points in the same frame; conversion
//! between frames is explicit:
//!
//! ```
//! use salus_comparison::{Lps, Point3, Ras};
//! use salus_comparison::uom::si::length::millimeter;
//!
//! let a: Point3<Lps> = Point3::new(1.0, 2.0, 3.0);
//! let b: Point3<Ras> = Point3::new(-1.0, -2.0, 3.0);
//! let d = a.distance(&b.to_lps());
//! assert!(d.get::<millimeter>().abs() < 1e-9);
//! ```
//!
//! Mixing frames is rejected at compile time:
//!
//! ```compile_fail
//! use salus_comparison::{Lps, Point3, Ras};
//!
//! let a: Point3<Lps> = Point3::new(1.0, 2.0, 3.0);
//! let b: Point3<Ras> = Point3::new(-1.0, -2.0, 3.0);
//! let _ = a.distance(&b);
//! ```
//!
//! # PHI-safe logging
//!
//! Ordinary messages are accepted:
//!
//! ```
//! use salus_comparison::log_info;
//!
//! log_info("accepted");
//! ```
//!
//! A protected identifier is rejected, by reference or by value:
//!
//! ```compile_fail
//! use salus_comparison::{log_info, PatientId};
//!
//! let id = PatientId::new("example-id");
//! log_info(&id);
//! ```
//!
//! ```compile_fail
//! use salus_comparison::{log_info, PatientId};
//!
//! let id = PatientId::new("example-id");
//! log_info(id);
//! ```

#![forbid(unsafe_code)]
#![warn(missing_docs)]

use std::fmt;
use std::marker::PhantomData;

pub use uom;

use uom::si::f64::Length;
use uom::si::length::millimeter;

// ---------------------------------------------------------------------------
// Coordinate frames
// ---------------------------------------------------------------------------

/// A patient-anatomical coordinate frame marker ([`Lps`] or [`Ras`]).
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not a coordinate Frame",
    label = "expected a coordinate Frame marker here",
    note = "use `salus_comparison::Lps` or `salus_comparison::Ras` as the Frame of a `Point3`"
)]
pub trait Frame {}

/// Left-Posterior-Superior frame marker (DICOM / ITK convention).
pub struct Lps;

/// Right-Anterior-Superior frame marker (NIfTI / 3D Slicer convention).
pub struct Ras;

impl Frame for Lps {}
impl Frame for Ras {}

/// A point in millimetres, tagged at the type level with its [`Frame`].
///
/// The only ways to change frame are `Point3<Lps>::to_ras` and
/// `Point3<Ras>::to_lps`, which apply the actual axis flip.
///
/// A non-frame tag is rejected:
///
/// ```compile_fail
/// use salus_comparison::Point3;
///
/// let _p: Point3<String> = Point3::new(0.0, 0.0, 0.0);
/// ```
pub struct Point3<S: Frame> {
    x_mm: f64,
    y_mm: f64,
    z_mm: f64,
    frame: PhantomData<fn() -> S>,
}

impl<S: Frame> Point3<S> {
    /// Creates a point from coordinates in millimetres in frame `S`.
    pub fn new(x_mm: f64, y_mm: f64, z_mm: f64) -> Self {
        Point3 {
            x_mm,
            y_mm,
            z_mm,
            frame: PhantomData,
        }
    }

    /// Euclidean distance to another point in the **same** frame.
    pub fn distance(&self, other: &Self) -> Length {
        let dx = self.x_mm - other.x_mm;
        let dy = self.y_mm - other.y_mm;
        let dz = self.z_mm - other.z_mm;
        Length::new::<millimeter>((dx * dx + dy * dy + dz * dz).sqrt())
    }
}

impl Point3<Lps> {
    /// Converts an LPS point to RAS by negating x and y.
    pub fn to_ras(&self) -> Point3<Ras> {
        Point3::new(-self.x_mm, -self.y_mm, self.z_mm)
    }
}

impl Point3<Ras> {
    /// Converts a RAS point to LPS by negating x and y.
    pub fn to_lps(&self) -> Point3<Lps> {
        Point3::new(-self.x_mm, -self.y_mm, self.z_mm)
    }
}

// ---------------------------------------------------------------------------
// Protected health information
// ---------------------------------------------------------------------------

/// An opaque patient identifier (protected health information).
///
/// The identifier is stored privately. There is no accessor, no `Display`,
/// and `Debug` is redacted.
///
/// ```
/// use salus_comparison::PatientId;
///
/// let id = PatientId::new("example-id");
/// assert_eq!(format!("{:?}", id), "PatientId(<redacted>)");
/// ```
///
/// Cloning is allowed and the clone stays protected. Logging a constant
/// message after cloning is fine:
///
/// ```
/// use salus_comparison::{log_info, PatientId};
///
/// let id = PatientId::new("example-id");
/// let copy = id.clone();
/// assert_eq!(format!("{:?}", copy), "PatientId(<redacted>)");
/// log_info("patient record processed");
/// ```
///
/// A clone still cannot be logged:
///
/// ```compile_fail
/// use salus_comparison::{log_info, PatientId};
///
/// let id = PatientId::new("example-id");
/// log_info(id.clone());
/// ```
///
/// ```compile_fail
/// use salus_comparison::{log_info, PatientId};
///
/// let id = PatientId::new("example-id");
/// let copy = id.clone();
/// log_info(&copy);
/// ```
///
/// A clone has no `Display`, so it cannot be formatted as text:
///
/// ```compile_fail
/// use salus_comparison::PatientId;
///
/// let id = PatientId::new("example-id");
/// let _ = format!("{}", id.clone());
/// ```
#[derive(Clone)]
pub struct PatientId {
    #[allow(dead_code)]
    value: String,
}

impl PatientId {
    /// Wraps a raw identifier as protected data.
    pub fn new(value: &str) -> Self {
        PatientId {
            value: value.to_owned(),
        }
    }
}

impl fmt::Debug for PatientId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("PatientId(<redacted>)")
    }
}

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

/// An ordinary, non-sensitive log message.
///
/// Implemented for `&str` and `String`; deliberately **not** implemented for
/// [`PatientId`].
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not an ordinary loggable message",
    label = "this value may contain protected health information (PHI) and cannot be logged",
    note = "`log_info` only accepts plain text such as `&str` or `String`",
    note = "protected identifiers like `PatientId` must never be written to logs; log a non-identifying description instead"
)]
pub trait Loggable {
    /// The text to be logged.
    fn log_text(&self) -> &str;
}

impl Loggable for &str {
    fn log_text(&self) -> &str {
        self
    }
}

impl Loggable for String {
    fn log_text(&self) -> &str {
        self
    }
}

/// Writes an ordinary informational message to standard output.
pub fn log_info<M: Loggable>(message: M) {
    println!("{}", message.log_text());
}
