#![forbid(unsafe_code)]

use salus_comparison::uom::si::f64::Mass;
use salus_comparison::uom::si::length::millimeter;
use salus_comparison::uom::si::mass::{gram, milligram};
use salus_comparison::{log_info, Lps, Point3, Ras};

// Salus의 단위·좌표·보호 식별자 예제와 같은 입력을 사용한다. 환산값과 거리, 일반 로그의 실제 출력을 비교할 수 있다.
fn main() {
    // 단위: 250 mg + 750 mg을 그램 단위로 읽는다. 시연 프로그램의 결과는
    // 정수이므로 소수부 없이 표시한다.
    let total = Mass::new::<milligram>(250.0) + Mass::new::<milligram>(750.0);
    println!("{:.0} g", total.get::<gram>());

    // 좌표계: 독립적으로 생성한 두 점이며, RAS 점은 거리를 측정하기 전에
    // 명시적으로 LPS로 변환한다.
    let a: Point3<Lps> = Point3::new(1.0, 2.0, 3.0);
    let b: Point3<Ras> = Point3::new(-1.0, -2.0, 3.0);
    let distance = a.distance(&b.to_lps());
    println!("{} mm", distance.get::<millimeter>());

    // PHI: 일반 상수 메시지만 로깅한다.
    log_info("accepted");
}
