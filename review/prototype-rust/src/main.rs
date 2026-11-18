#![forbid(unsafe_code)]

use salus_comparison::uom::si::f64::Mass;
use salus_comparison::uom::si::length::millimeter;
use salus_comparison::uom::si::mass::{gram, milligram};
use salus_comparison::{log_info, Lps, Point3, Ras};

fn main() {
    // Units: 250 mg + 750 mg, read out in grams. The demonstrator's result is
    // integral, so it is presented without a fractional part.
    let total = Mass::new::<milligram>(250.0) + Mass::new::<milligram>(750.0);
    println!("{:.0} g", total.get::<gram>());

    // Frames: two independently constructed points; the RAS one is
    // explicitly converted to LPS before measuring the distance.
    let a: Point3<Lps> = Point3::new(1.0, 2.0, 3.0);
    let b: Point3<Ras> = Point3::new(-1.0, -2.0, 3.0);
    let distance = a.distance(&b.to_lps());
    println!("{} mm", distance.get::<millimeter>());

    // PHI: only an ordinary constant message is logged.
    log_info("accepted");
}
