//! Salus 언어 실험을 위한 일반 Rust 기준 구현이다.
//!
//! 이 크레이트는 관용적인 안정판 Rust(와 `uom` 크레이트)가 세 가지 안전 속성에 대해
//! 무엇을 할 수 있는지 보여 준다.
//!
//! 1. **측정 단위** — 다시 내보낸 [`uom`] 크레이트로 보장한다.
//! 2. **좌표계** — [`Frame`] 표지([`Lps`] 또는 [`Ras`])로 태그된 [`Point3`]로
//!    보장한다.
//! 3. **보호 건강 정보(PHI)** — 불투명한 [`PatientId`] 타입으로 보장하며, 이 타입은
//!    [`log_info`]에 전달할 수 없다.
//!
//! # 질량 연산
//!
//! 같은 차원의 양은 더할 수 있다.
//!
//! ```
//! use salus_comparison::uom::si::f64::Mass;
//! use salus_comparison::uom::si::mass::{gram, milligram};
//!
//! let total = Mass::new::<milligram>(250.0) + Mass::new::<milligram>(750.0);
//! assert!((total.get::<gram>() - 1.0).abs() < 1e-9);
//! ```
//!
//! 질량에 시간을 더하면 컴파일 시점에 거부된다.
//!
//! ```compile_fail
//! use salus_comparison::uom::si::f64::{Mass, Time};
//! use salus_comparison::uom::si::mass::milligram;
//! use salus_comparison::uom::si::time::second;
//!
//! let _nonsense = Mass::new::<milligram>(250.0) + Time::new::<second>(1.0);
//! ```
//!
//! # 좌표계
//!
//! 거리는 같은 좌표계에 있는 점 사이에서만 정의되며, 좌표계 간 변환은
//! 명시적으로 해야 한다.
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
//! 좌표계를 섞으면 컴파일 시점에 거부된다.
//!
//! ```compile_fail
//! use salus_comparison::{Lps, Point3, Ras};
//!
//! let a: Point3<Lps> = Point3::new(1.0, 2.0, 3.0);
//! let b: Point3<Ras> = Point3::new(-1.0, -2.0, 3.0);
//! let _ = a.distance(&b);
//! ```
//!
//! # PHI 안전 로깅
//!
//! 일반 메시지는 허용된다.
//!
//! ```
//! use salus_comparison::log_info;
//!
//! log_info("accepted");
//! ```
//!
//! 보호 식별자는 참조로 전달하든 값으로 전달하든 거부된다.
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
// 좌표계
// ---------------------------------------------------------------------------

/// 환자 해부학적 좌표계 표지([`Lps`] 또는 [`Ras`])다.
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not a coordinate Frame",
    label = "expected a coordinate Frame marker here",
    note = "use `salus_comparison::Lps` or `salus_comparison::Ras` as the Frame of a `Point3`"
)]
pub trait Frame {}

/// 좌-후-상(Left-Posterior-Superior) 좌표계 표지다(DICOM / ITK 관례).
pub struct Lps;

/// 우-전-상(Right-Anterior-Superior) 좌표계 표지다(NIfTI / 3D Slicer 관례).
pub struct Ras;

impl Frame for Lps {}
impl Frame for Ras {}

/// 밀리미터 단위의 점으로, 타입 수준에서 자신의 [`Frame`]으로 태그된다.
///
/// 좌표계를 바꾸는 유일한 방법은 `Point3<Lps>::to_ras`와
/// `Point3<Ras>::to_lps`이며, 이들은 실제 축 반전을 적용한다.
///
/// 좌표계가 아닌 태그는 거부된다.
///
/// ```compile_fail
/// use salus_comparison::Point3;
///
/// let _p: Point3<String> = Point3::new(0.0, 0.0, 0.0);
/// ```
// 좌표계 마커를 타입에 담아 같은 숫자의 세 좌표라도 서로 다른 좌표계끼리 바로 거리를 구할 수 없게 한다.
pub struct Point3<S: Frame> {
    x_mm: f64,
    y_mm: f64,
    z_mm: f64,
    frame: PhantomData<fn() -> S>,
}

impl<S: Frame> Point3<S> {
    /// 좌표계 `S`에서 밀리미터 단위 좌표로 점을 생성한다.
    pub fn new(x_mm: f64, y_mm: f64, z_mm: f64) -> Self {
        Point3 {
            x_mm,
            y_mm,
            z_mm,
            frame: PhantomData,
        }
    }

    /// **같은** 좌표계에 있는 다른 점까지의 유클리드 거리다.
    pub fn distance(&self, other: &Self) -> Length {
        let dx = self.x_mm - other.x_mm;
        let dy = self.y_mm - other.y_mm;
        let dz = self.z_mm - other.z_mm;
        Length::new::<millimeter>((dx * dx + dy * dy + dz * dz).sqrt())
    }
}

impl Point3<Lps> {
    /// x와 y의 부호를 반전하여 LPS 점을 RAS로 변환한다.
    pub fn to_ras(&self) -> Point3<Ras> {
        Point3::new(-self.x_mm, -self.y_mm, self.z_mm)
    }
}

impl Point3<Ras> {
    /// x와 y의 부호를 반전하여 RAS 점을 LPS로 변환한다.
    pub fn to_lps(&self) -> Point3<Lps> {
        Point3::new(-self.x_mm, -self.y_mm, self.z_mm)
    }
}

// ---------------------------------------------------------------------------
// 보호 건강 정보
// ---------------------------------------------------------------------------

/// 불투명한 환자 식별자(보호 건강 정보)다.
///
/// 식별자는 비공개로 저장된다. 접근자도 `Display`도 없으며,
/// `Debug` 출력은 가려진다.
///
/// ```
/// use salus_comparison::PatientId;
///
/// let id = PatientId::new("example-id");
/// assert_eq!(format!("{:?}", id), "PatientId(<redacted>)");
/// ```
///
/// 복제는 허용되며 복제본도 보호 상태를 유지한다. 복제한 뒤 상수
/// 메시지를 로깅하는 것은 문제없다.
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
/// 복제본도 여전히 로깅할 수 없다.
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
/// 복제본에는 `Display`가 없으므로 텍스트로 서식화할 수 없다.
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
    /// 원시 식별자를 보호 데이터로 감싼다.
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
// 로깅
// ---------------------------------------------------------------------------

/// 민감하지 않은 일반 로그 메시지다.
///
/// `&str`와 `String`에 대해 구현되며, [`PatientId`]에 대해서는 의도적으로
/// 구현하지 **않는다**.
#[diagnostic::on_unimplemented(
    message = "`{Self}` is not an ordinary loggable message",
    label = "this value may contain protected health information (PHI) and cannot be logged",
    note = "`log_info` only accepts plain text such as `&str` or `String`",
    note = "protected identifiers like `PatientId` must never be written to logs; log a non-identifying description instead"
)]
// 일반 로그에 허용한 타입만 이 경계를 통과한다. 환자 식별자를 평문으로 변환할 수 있는 타입과 로그에 넘길 수 있는 타입을 구별한다.
pub trait Loggable {
    /// 로깅할 텍스트다.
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

/// 일반 정보 메시지를 표준 출력에 쓴다.
pub fn log_info<M: Loggable>(message: M) {
    println!("{}", message.log_text());
}
