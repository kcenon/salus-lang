# Participant Guide

> **Language**: **English** | [한국어](participant.ko.md)

The goal is to fix the given function so that it performs the required behavior. Input values from the public examples may be replaced with other values. Use one editor, this guide, and the actual diagnostics from each language. Each task has a 15-minute time limit, and you may withdraw at any time.

Edit `task.sal` or `task.rs` as indicated by the facilitator. Keep the function name, parameters, and return type unchanged. Repeated checks run only the public inputs. Submission is allowed once, after which the facilitator opens the next task.

| Operation | Salus | Rust |
|---|---|---|
| Types and values | `f64[mg]`, `5[mg]`, `f64[s]`, `3[s]` | `Mass::new::<milligram>(5.0)`, `Time::new::<second>(3.0)` |
| Quantity arithmetic | Use `+`, `-` on two quantities with the same unit | Use `+`, `-` on two quantities with the same dimension |
| Coordinates and distance | `Point3<Lps>`, `Point3<Ras>`, `p.distance(q)` | `Point3<Lps>`, `Point3<Ras>`, `p.distance(&q)` |
| Coordinate frame conversion | `Affine::<출발,도착>::flip_xy() * p` | `p.to_lps()`, `p.to_ras()` |
| Strings and logging | `str`, `f"status {text}"`, `log::info(text)` | `&str`, `format!("status {}", text)`, `log_info(text)` |
| Protected identifiers | `Phi<str>`, `id.clone()` | `PatientId`, `id.clone()` |

Use the working directory and pseudonym provided by the facilitator. The example below runs from the repository root with working directory `/tmp/practice` and pseudonym `P01`.

```sh
python3 review/prototype-pilot/pilot.py check /tmp/practice P01
python3 review/prototype-pilot/pilot.py submit /tmp/practice P01
```

If you close the terminal and return to the same task, run `start` again with the path and pseudonym given by the facilitator. Your previously edited file and running timer will continue from where you left off.
