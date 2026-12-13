# G3b CT HU 오라클과 최소 대조 구성 제안

> **언어**: [English](g3b-ct-hu.md) | **한국어**

승인 타깃마다 합성 입력 **최소 42건, 두 경로 각각 불일치 0건**과 아래 하위 구성·범위·수치 정책을 채택했다. [2026-11-24 G0 위임 판정](g0-review.md) 의료 계산의 공통 오류를 찾기 위해 각 구현의 결과를 미리 정한 기대값과 직접 대조한다. 대상 프로그램·시험 데이터·어댑터는 P3b 정식 실행 전에 고정한다. G2의 398건 단위 환산은 별도 기준이다. [G3b 관문](../08-roadmap.ko.md#833-관문) · [G2 채택 기준](m1-unit-oracle.ko.md#g2-최소-사례와-채택-기준)

## DICOM 근거와 입력 경계

- **HU 판정.** 2026-11-24에 확인한 DICOM 2026e PS3.3 C.8.2.1 표 C.8-3에서 classic CT의 선형 환산은 `m × SV + b`다. Image Type의 첫째 값이 `ORIGINAL`, 셋째 값이 `LOCALIZER` 이외이고, Multi-energy CT Acquisition이 없거나 `NO`이면 결과 단위는 HU다. 출력이 HU 이외이거나 다중 에너지 획득이 `YES`이면 Rescale Type이 필요하다. 다른 CT에서 HU를 명시할 수 있으며 Enhanced CT는 프레임의 속성과 Pixel Value Transformation을 사용한다. 이 제안은 단일 프레임 classic CT 중 `ORIGINAL`·`AXIAL`과 다중 에너지 없음/`NO`로 한정하고, 이 조건에서 Rescale Type 누락과 명시적 `HU`를 허용한다. 조건과 모순되는 단위에는 HU 값을 발행하지 않는다. [PS3.3 A.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_A.3.html) · [C.8.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html) · [C.8.15.3.10](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.15.3.10.html)
- **저장 셀.** Samples per Pixel은 1, Photometric Interpretation은 MONOCHROME1/2, Bits Allocated는 16, Bits Stored는 12~16, High Bit는 Bits Stored−1이다. 비압축 Implicit/Explicit VR Little Endian의 2바이트 셀을 쓰고, 미사용 상위 비트를 버린다. Pixel Representation이 0이면 부호 없이 읽고, 1이면 High Bit를 2의 보수 부호 비트로 읽는다. [PS3.3 C.8.2.1.1.2~.6](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html#sect_C.8.2.1.1) · [PS3.5 §8.1.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_8.html#sect_8.1.1) · [PS3.5 부속서 A](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_A.html)
- **패딩과 DS.** Pixel Padding Value와 선택적인 Range Limit은 환산 전 저장값 영역에서 해석한다. 범위는 양 끝을 포함하며, MONOCHROME2와 MONOCHROME1의 순서 제약을 각각 확인한다. 이 제안은 패딩 픽셀에 별도 표시를 남기고 HU 값을 발행하지 않는다. 양쪽 환산 계수에 쓰는 DS는 최대 16바이트이며 주변 ASCII 공백, 부호, 소수점과 지수 표기를 허용한다. [PS3.3 C.7.5.1.1.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.7.5.html#sect_C.7.5.1.1.2) · [PS3.5 §6.2 표 6.2-1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_6.2.html)

오라클은 추출된 메타데이터, 픽셀 수와 합성 셀 바이트를 받는다. DICOM 파일·VR 파싱, Image Type 둘째 값 등 IOD 전체의 검증, 해상도와 프레임 선택, 압축 해제, 별도 Modality LUT나 Real World Value Mapping, 창폭·창위 및 렌더링은 이 대조 범위 밖이다. `AXIAL`은 DICOM에서 관상·시상·사선 단면도 포함하는 단면 영상 값이다. Enhanced CT·다중 에너지·localizer 등은 대표 입력으로 범위 거부를 확인한다. 비 HU 영상의 처리는 각 IOD·매핑에서 별도로 정의한다.

## 최소 구성과 합격 조건

| 분류 | 최소 | 고정 기대값 |
| --- | ---: | --- |
| 저장 셀 | 10 | 12~16비트 × 부호 있음/없음. 0, 양수, 부호 경계·최댓값과 미사용 상위 비트를 포함한 셀의 해석 |
| 선형 환산 | 6 | 절편 −1024, 명시적 HU와 분수·지수, 음수 기울기, 분리 반올림, 최소 정규값 아래의 비영(非零) 계수와 0 정규화의 결과 비트 |
| 패딩 | 3 | 단일 값과 MONOCHROME2/1의 포함 범위. 패딩에 HU 없음, 인접 비패딩에 HU |
| 부적합 입력 | 17 | 저장 형식·길이, 계수 누락·표기·크기, 무효 패딩, 단위 모순과 계산 넘침의 거부 분류 |
| 범위 밖 | 6 | Enhanced CT, 압축·Big Endian, localizer, HU를 명시한 파생·다중 에너지 CT에는 이 경로의 HU 없음 |

수치 정책은 DS 계수를 binary64 최근접 짝수로 변환한 뒤 곱셈과 덧셈을 각각 반올림하는 것이다. 오라클은 DS의 수학적 0을 양의 0으로 취급한다. 기울기 0, binary64에서 0으로 소실되는 0 이외 계수와 비유한 계수·결과는 거부한다. DS 지수의 절댓값은 Python 오라클에서 분수 계산 크기를 제한하기 위해 400까지 받는다. 이 수치 정책은 DICOM과 별도로 정한 프로젝트 정책이다. 거부 결과에 앞서 처리한 일부 픽셀도 발행하지 않는다. [Salus 수치 결정성 설계](../02-syntax.ko.md#23-바인딩과-기본-타입)

건수는 고유 입력 ID로 센다. 픽셀 수·재실행·두 엔진의 관측은 건수를 늘리지 않는다. MIR와 생성 네이티브의 제품 경로가 준비되면 승인 타깃마다 두 경로를 각각 42건 전부 대조한다. 정상은 저장값·패딩 표시·HU binary64 비트 전부가 맞아야 한다. 범위 밖·부적합 사례는 합의한 상태·사유로 거부되고 대체값이나 일부 HU를 발행하지 않아야 한다. 시험 누락이나 관측 불가가 있으면 판정은 미완료다. `kcenon`이 정식 타깃과 어댑터, 상태·사유 매핑, 원시 비트 추출 및 관측 로그 보존 방법을 확정한다.

## 실행한 리허설과 실제 대상

저장소 루트에서 Python 3.9 이상으로 실행한다. [고정 입력과 기대 응답](../../review/m1-hu/corpus.json) · [오라클](../../review/m1-hu/oracle.py)

```sh
python3 -IB review/m1-hu/oracle.py
shasum -a 256 review/m1-hu/corpus.json
```

macOS arm64 Python 3.9.6에서 42건 모두 기대값과 일치했다. 합성 말뭉치의 SHA-256은 `dce6cc1b46db01d769b7491b906fa701750d048bf7a7cbbe3f5cd82307a86820`이다. 기대 저장값은 각 셀 패턴에서 손으로 정했고, 계산이 정확히 표현되는 값은 정수·분수에서, 비트 경계는 별도 산술로 도출했다. 예를 들어 SV 3, 기울기 0.1, 절편 −0.3의 정확한 십진 결과는 0이다. binary64 기울기의 세 배를 반올림하면 `0x1.3333333333334p-2`이고, binary64 절편과 더하면 `2^-54`다. 같은 binary64 계수로 곱셈과 덧셈을 합쳐 반올림하면 `2^-55`다.

동일한 말뭉치와 코드를 임시 디렉터리에 복사해 한 번에 한 동작만 바꿔 실행했다. 부호를 항상 bit 15에서 읽도록 `(modulus >> 1)`을 `(1 << 15)`으로 바꾸면 12~15비트 signed 네 건과 signed 패딩 한 건이 불일치했다(37/42, 종료 1). `product + intercept`를 `float(Fraction.from_float(slope) * stored + Fraction.from_float(intercept))`로 바꾸되 기존 곱셈·덧셈 결과가 비유한 경우에는 그 거부 경로를 유지하면 `binary64-two-rounds` 한 건이 불일치했다(41/42, 종료 1).

현재 C-STORE 시험은 수신한 DICOM의 픽셀 메타데이터와 저장 바이트를 대조하고, 뷰어 예제는 예정된 `measure::sample` 인터페이스를 보여 준다. [C-STORE 저장 시험](../../tests/dicom/test_store.py) · [뷰어 예제](../../examples/viewer_4panel.sal) · [v1 타깃](../08-roadmap.ko.md#812-v1의-범위)

## 2026-12-10 Linux x86-64 MIR·네이티브 두 경로 대조 결과 (이슈 #25)

GitHub Actions `ubuntu-latest` Linux x86-64 러너(`.github/workflows/linux-x86-64-g3b.yml`, run `48532459621`, `x86_64`, Linux `7.0.0-1020-azure`, `16366636 KiB` RAM, `Ubuntu clang version 21.1.8`, `Python 3.14.4`)에서 `review/m1-hu/compare_engines.py`로 합성 말뭉치 42건(`corpus.json` SHA-256 `dce6cc1b46db01d769b7491b906fa701750d048bf7a7cbbe3f5cd82307a86820`)을 **Salus MIR**(`salus run --engine mir`)과 **Salus 네이티브**(`salus build` ELF) 두 경로로 각각 실행해 독립 오라클의 저장값·패딩 표시·binary64 원시 비트(`value.hex()`)·거부 분류(`invalid` 17건, `outside-scope` 6건)와 대조했다.

| 경로 | 실행 대상 | 총 건수 | 일치 | 불일치 | 거부 사례 (`invalid`+`outside-scope`) |
|---|---|---:|---:|---:|---:|
| 독립 오라클 | `review/m1-hu/oracle.py` | 42 | 42 | 0 | 23 |
| 경로 1 (Salus MIR) | `salus run --engine mir` (`review/m1-hu/compare_engines.py`) | 42 | 42 | 0 | 23 |
| 경로 2 (Salus 네이티브) | `salus build` Linux x86-64 ELF (`review/m1-hu/compare_engines.py`) | 42 | 42 | 0 | 23 |

- **원자료**: [env.txt](../../review/m1-hu/evidence/5fd1439-linux-x86-64/env.txt) · [hu-oracle-42.txt](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-oracle-42.txt) · [hu-two-paths-42.json](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-two-paths-42.json)
- **계약 시험**: `python3 -IB tests/m1/test_hu_two_paths.py -v` (`tools/verify.py` `m1-hu-two-paths` 단계 및 `.github/workflows/linux-x86-64-g3b.yml` 상시 연결)
