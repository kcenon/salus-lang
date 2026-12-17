# 06. 의료 표준 라이브러리 ②: PACS · 3D View Rendering

> **언어**: [English](06-pacs-3d.md) | **한국어**

> **일정**([08](08-roadmap.ko.md) 8.3, 8.12, 8.13)
> - **v1(P3b)**: 6.1의 데이터 모델, 6.2의 C-ECHO·C-STORE SCP(영상 게이트웨이), 6.6의 좌표계 가운데 Voxel·Lps·Ras, 6.10의 DIMSE 트레이스
> - **v1 다음 단계(P4)**: 6.2의 SCU(이전 검사 가져오기)와 미니 PACS(색인, C-FIND·C-MOVE·C-GET SCP), 6.3 DICOMweb, 6.4 비식별화, 6.5의 코덱 통합
> - **v1 밖(단계 미정)**: MWL, MPPS, Storage Commitment
> - **장기 로드맵(3D 렌더링, GUI 기반)**: 6.6의 World·Screen 좌표, 6.7~6.9, 6.10의 나머지(핫 리로드, GPU 트레이스, 프레임 캡처)

## 6.1 DICOM 데이터 모델

프로토타입에서 재현할 수 있는 영상 관련 연산은 LPS·RAS 좌표 변환, 거리 계산, 그리고 정수 배열을 분할 처리하는 타일 CPU job입니다. JPEG-LS 프레임 복호화 실험은 C++ 비교 도구에서 CPU job 크기와 워커 배정을 변경해 가며 측정했습니다. Salus로 작성한 루프백 실습은 합성 데이터로 C-ECHO와 비압축 CT C-STORE를 송수신하고 PS3.10 파일을 보관하며, Study Root의 C-FIND·C-MOVE·C-GET으로 조회하고 가져옵니다([DICOM 실습](../examples/dicom/README.ko.md)). 컴파일 타임 사전을 사용하는 DICOM 파일 파서, 제품 PACS 서비스, 화면 렌더러는 아래 제품 단계에 속합니다. [좌표 실습](usage.ko.md#ras와-lps를-맞춰-거리-계산하기) · [코덱 실험 조건](prereg/thread-pool-jobs.ko.md#jpeg-ls-프레임-복호화-비교)

```salus
import med.dicom.{Dataset, Tag, tag};

let ds = Dataset::read_file("CT.1.2.410.200001.1.dcm")?;   // Part 10. 픽셀 데이터는 지연 로딩(mmap)

let name     = ds.get(tag::PatientName)?;      // 타입: Phi<PersonName>?  ← 사전이 결정한다
let thick    = ds.get(tag::SliceThickness)?;   // 타입: f64[mm]?          ← DS에 단위가 붙는다
let modality = ds.get(tag::Modality)?;         // 타입: Modality?         ← CS 정의어는 열린 열거형(Other 포함)
let csa      = ds.get_private("SIEMENS CSA HEADER", 0x0029, 0x10)?;   // 사설 태그: 사설 생성자로 블록을 찾는다
```

- **사전**은 DICOM 표준(PS3.6) XML에서 생성한 컴파일 타임 상수입니다. `tag::PatientName`은 `Tag<PN>` 타입이므로, 대부분의 태그는 **태그가 곧 반환 타입을 결정**합니다. [CL-56] 예외는 세 가지입니다.
  - **VR이 여럿인 태그**: Pixel Data(`OB`/`OW`), Smallest Image Pixel Value(`US`/`SS`) 같은 태그는 `Tag<OneOf<US, SS>>`로 두며, 실제 VR은 Pixel Representation이나 전송 구문(Transfer Syntax)으로 결정합니다.
  - **사설 태그와 UN**: 사설 생성자(private creator)로 블록을 찾은 뒤, 원시 바이트와 VR로 다룹니다. 요소 번호만으로 읽으면 다른 제조사의 블록을 잘못 읽을 수 있습니다.
  - **사전과 다른 VR**: 실제 파일의 VR이 사전과 다를 수 있습니다. 읽을 때는 파일의 VR을 따르고, 불일치는 `ParseReport`에 기록합니다.
- **CS 정의어**(Defined Terms)는 표준이 개정될 때 새 값이 추가됩니다. 따라서 닫힌 열거형이 아니라 `Other(String)`을 포함한 열린 열거형(enum)으로 정의합니다.
- **`Result`와 `T?`의 역할 분담**: `Result`는 값을 디코딩하는 도중 발생한 오류를, 반환 타입의 옵셔널(`T?`)은 값이 없음을 나타냅니다. `get()`은 속성이 없거나 값이 비어 있으면 `None`을 반환합니다. Type 2 속성처럼 "비어 있음"과 "없음"을 구분해야 하면 `attr()`을 사용합니다. 결과는 `Absent`, `Empty`, `Value(T)` 중 하나입니다. [CL-56]
- **단위가 정해진 속성**(Slice Thickness, Pixel Spacing 등)은 단위 타입으로 반환합니다. 같은 mm라도 기준면이 다를 수 있습니다. 예를 들어 투사 영상의 Imager Pixel Spacing은 검출기 면에서 측정한 값이므로, 확대 보정 없이 환자 크기로 사용하면 안 됩니다. 따라서 측정 API는 Pixel Spacing Calibration Type 같은 기준 정보를 함께 받습니다.
- **식별 속성**(PS3.15 Annex E 기준)은 자동으로 `Phi<…>`가 됩니다. 식별자처럼 비교·해시에 쓰는 값은 전용 접근자가 `#[phi]` 뉴타입으로 반환합니다. 예를 들어 `inst.patient_id()`는 `PatientId`를, `inst.accession()`은 `AccessionNo`를 반환합니다. 태그별 반환 타입 표는 사전 생성기가 함께 생성합니다. [CL-56]

### 문자셋

- Specific Character Set `(0008,0005)`에 따라 디코딩합니다. `ISO_IR 192`(UTF-8), `ISO 2022 IR 149`(KS X 1001 한글) 등을 지원하며, 내부 표현은 UTF-8로 통일합니다.
- PN 값의 세 표기 그룹을 모두 다룹니다. 알파벳, 한자, 한글 표기를 `=`로 구분합니다(예: `Hong^Gildong=洪^吉洞=홍^길동`).
- Specific Character Set이 빠졌거나 잘못 설정된 국내 장비가 있습니다. 따라서 AE별로 기본 문자셋을 설정으로 덮어쓸 수 있습니다.
- KS X 1001(`ISO 2022 IR 149`)의 단일 2바이트 완성형 한글 음절은 2,350자입니다. `힣`처럼 그 범위 밖의 음절을 교환하려면 `ISO_IR 192`(UTF-8)를 권장합니다. 레거시 PN에서 구분자 뒤에 필요한 문자셋 지정과 두 전송 구문은 합성 파일에서 대조합니다. [M1 Part 10 테스트 세트(corpus)](prereg/dicom-network.ko.md#m1-합성-part-10-말뭉치)
- 디코딩에 실패하면 대체 문자를 넣지 않고 오류로 보고합니다. [CL-50]
- 국내 장비에서 환자 이름이 깨지는 문제를 라이브러리 한 곳에서 일관되게 처리합니다. 다만 원본의 문자셋 정보가 빠졌거나 잘못되었다면, 별도 설정 없이 자동으로 복구할 수는 없습니다.

### IOD를 구조체에 매핑

```salus
#[derive(DicomIod)]
#[iod(CtImage)]                                    // 필수 모듈과 Type 1/2 속성 검증 코드를 생성한다
struct CtSlice {
    #[tag(SopInstanceUid)]          uid:      Uid;
    #[tag(ImagePositionPatient)]    position: Point3<Lps>;     // 좌표계 타입으로 바로 받는다
    #[tag(ImageOrientationPatient)] orient:   [Vec3<Lps>; 2];
    #[tag(PixelSpacing)]            spacing:  PixelSpacing;    // { row, col }. 값의 순서는 행 간격, 열 간격이다
    rescale: Rescale;     // Slope, Intercept, Rescale Type과 IOD 규칙
    pixels:  PixelData;   // 저장값의 타입(i16/u16 등)은 Pixel Representation과 Bits Stored로 정한다
}
```

- **이름 있는 필드**: Pixel Spacing은 이름 없는 배열이 아니라 `{ row, col }` 구조체로 받습니다. 픽셀이 정사각형이 아닐 때 두 축을 바꿔 쓰는 실수를 방지하기 위함입니다.
- **출력 단위**: classic CT에서 Image Type 첫째 값이 `ORIGINAL`이고 셋째 값이 `LOCALIZER` 이외이며 Multi-energy CT Acquisition이 없거나 `NO`이면 출력은 HU입니다. 출력이 HU 외의 값이거나 다중 에너지 획득이 `YES`이면 Rescale Type `(0028,1054)`이 필요합니다. `RescaledValue`의 단위는 각 IOD 조건과 선언을 함께 확인합니다. P3b의 classic CT 선형 경로에서는 Bits Stored 밖의 비트를 버리고 Pixel Representation으로 부호를 해석합니다. 저장값에 Rescale Slope를 곱하고 Rescale Intercept를 더하며, HU 조건과 선언이 모순되는 결과는 HU로 내보내지 않습니다. [CL-77] [DICOM PS3.3 C.8.2.1 표 C.8-3](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html)
- **저장값 타입**: CT Image 모듈은 Pixel Representation을 제한하지 않습니다. 따라서 부호 없는 16비트 저장값을 `i16`으로 가정하면 오버플로가 발생합니다.
- **HU와 종류 태그(kind tag)**: HU는 UCUM `[hnsf'U]`의 별칭(alias)입니다. UCUM에서 `[hnsf'U]`는 값이 1인 무차원 단위여서, 차원만으로는 `%`나 다른 무차원 값과 구분되지 않습니다. 따라서 HU, SUV, Z_EFF 같은 임상 무차원 양을 종류 태그(kind tag)로 구분해 서로 섞이지 않게 하는 것이 목표입니다 [CL-14]. 종류 태그(kind tag)는 연구 과제이며, 구현되기 전까지는 뉴타입(`Hu` 등)으로 감쌉니다([03](03-safety.ko.md) 3.5).

## 6.2 PACS 네트워크 서비스(DIMSE)

| 서비스 | SCU(요청 측) | SCP(제공 측) |
|---|---|---|
| C-ECHO | `assoc.echo()` | 자동 |
| C-STORE | `assoc.store(&ds)` | `.on_store(handler)` |
| C-FIND | `assoc.find(Query::study()...)`: Stream | `.on_find(handler)` |
| C-MOVE / C-GET | `assoc.move_to(...)` / `assoc.get(...)`: Stream | `.on_move` / `.on_get` |
| MWL(모달리티 워크리스트) | `assoc.worklist(...)` | `.on_worklist` |
| MPPS | `assoc.mpps_create(...)` / `mpps_set(...)` | `.on_mpps` |
| Storage Commitment | `assoc.commit(...)` | `.on_commit` |

### 미니 PACS(SCP)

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
        .accept(sop::STORAGE_ALL)                        // 모든 저장 SOP 클래스
        .accept_transfer_syntaxes(ts::PREFERRED_LOSSLESS)
        .allow_callers(["CT01", "MR02", "VIEWER"])       // AE 허용 목록은 라우팅 필터다. 인증은 mTLS가 맡는다
        .on_store(async |req| { // expect-error: E_BORROW
            let (inst, issues) = req.dataset().parse_lenient()?;   // 파싱할 수 없는 데이터만 거부한다
            archive.put(&inst).await?;                   // SOP Instance UID 기준으로 멱등이다
            index.insert(&inst, &issues).await?;         // 표준 위반은 색인에 표시해 둔다
        })
        .on_find(async |q: Query| index.search(&q))      // C-FIND: Stream<Dataset>을 반환 // expect-error: E_BORROW
        .serve()
        .await
}
```

- **보관할 때는 원본 보존이 우선입니다.** 실제 장비가 보내는 영상에는 표준 위반이 흔합니다. 보관 단계에서 거부하면 영상을 유실할 수 있습니다. 따라서 파싱할 수 없는 경우만 거부하고, 나머지는 받아서 표시해 둡니다. 엄격한 검증은 뷰어와 측정처럼 영상을 실제로 사용하는 시점에 수행합니다.
- **AE 허용 목록은 인증이 아닙니다.** AE 제목(AE Title)은 호출자가 A-ASSOCIATE-RQ에 스스로 적는 값이라 위조할 수 있습니다. 인증은 mTLS가 담당하며, 인증서 주체와 AE 제목을 묶어 확인합니다. [CL-49]
- **보관과 색인 사이에서 중단될 때**: 원본을 먼저 쓰고 색인을 나중에 넣습니다. 둘 사이에서 프로세스가 중단되면 색인에 없는 원본이 남아 C-FIND로 찾을 수 없습니다. 따라서 시작할 때 색인에 없는 원본을 찾아 색인합니다 [CL-74]. 영상 게이트웨이의 작업 저널([05](05-network-hl7.ko.md) 5.8)과 동일한 문제이며, 세부 규칙은 P4에서 정합니다.

### SCU: 이전 검사 가져오기

```salus
var assoc = Association::connect("pacs.hospital.local:11112",
                                 calling: "SALUS_VIEW", called: "HOSP_PACS",
                                 tls: Tls::from_env()?).await?;
// STUDY 레벨에서는 Modality가 아니라 Modalities in Study(선택 키)로 질의한다.
// 이 키를 지원하지 않는 SCP는 조건을 무시하므로 받은 뒤에 다시 거른다. 응답 순서는 정해져 있지 않다
var studies = assoc.find(Query::study().patient_id(&pid).modalities_in_study(Modality::CT))
                   .collect().await?;
studies.retain(|s| s.modalities().contains(Modality::CT));
studies.sort_by(|a, b| b.study_datetime().cmp(&a.study_datetime()));   // 최근 검사부터
for st in studies.iter().take(3) {
    // C-GET은 저장 SOP 클래스의 SCP 역할을 협상해 두어야 한다. PACS마다 지원이 다르다
    assoc.get(st.study_uid()).for_each(|ds| cache.put(ds)).await?;
}
assoc.close().await?;   // 정상 종료(A-RELEASE). 닫지 않고 스코프를 벗어나면 소멸자가 A-ABORT만 보낸다
```

## 6.3 DICOMweb

```salus
// 사용자가 쓰는 앱은 SMART App Launch로 받은 토큰을 쓴다(서버 간 접근은 Backend Services, 05 5.3)
let web = dicomweb::Client::connect("https://pacs.hospital.local/dicomweb", auth: launch.token())?;
let hits   = web.qido_studies().patient_id(&pid).send().await?;   // QIDO-RS로 조건에 맞는 검사를 조회한다.
let series = web.wado_series(&study_uid, &series_uid).await?;     // WADO-RS의 multipart 응답으로 시리즈에 속한 인스턴스를 받는다.
web.stow(&[ds1, ds2]).await?;                                      // STOW-RS로 두 데이터셋을 보관한다.
```

같은 저장소(`Archive`/`Index`)를 DIMSE와 DICOMweb으로 동시에 서비스하도록 서버를 구성할 수 있습니다.

## 6.4 비식별화

```salus
let pseudo = ds.deidentify(
    Profile::Basic                                          // PS3.15 Annex E 기본 프로파일
        .with(DeidOption::RetainLongitudinalModifiedDates)  // 날짜를 일정량 옮겨 간격만 유지한다(Full Dates와 다른 옵션)
        .with(DeidOption::CleanPixelData)                   // 픽셀에 새겨진 PHI: 자동 검출 + 사람 검토
        .with(DeidOption::CleanRecognizableVisualFeatures), // 두부 CT/MR의 얼굴
    &uid_map,                                               // UID 재매핑을 연구 전체에서 일관되게. 재식별 키다
)?;                                                         // 타입: Dataset<Pseudonymized>
```

- **결과 타입**: 적용한 프로파일과 옵션이 결과 타입에 반영됩니다.
  - 재식별 키(`uid_map` 등)를 보관하면 `Dataset<Pseudonymized>`이고, 키를 파기하면 `Dataset<Anonymized>`입니다.
  - 가명화(Pseudonymization)한 데이터는 법적으로 가명정보입니다. 따라서 분리 보관, 처리 기록, 재식별 금지 의무가 따릅니다(개인정보 보호법 제28조의2 이하).
  - 연구용 내보내기 API는 이 두 타입만 받습니다. 따라서 비식별화를 건너뛸 수 없습니다(타입 상태 패턴). [CL-57]
- **Modified Dates 옵션의 표시**: 이 옵션을 사용하면 `Longitudinal Temporal Information Modified(0028,0303)`를 채우고, 적합성 선언에도 명시합니다.
- **Burned In Annotation(0028,0301)**: Type 3이라 자주 누락됩니다.
  - 값이 없으면 "알 수 없음"으로 간주하고, `YES`일 때와 동일하게 차단합니다. [CL-57]
  - 초음파(US)와 secondary capture(SC)처럼 픽셀에 글자가 새겨지는 일이 흔한 모달리티는 픽셀 정리와 사람의 검토를 반드시 거칩니다.
  - 자동 검출만으로 완전한 결과를 낸 방법은 아직 보고되지 않았습니다(MIDI 보고서).

## 6.5 코덱과 안전

- **지원 전송 구문**:
  - Implicit/Explicit VR Little Endian, Deflate
  - JPEG Baseline, JPEG Lossless, JPEG-LS, JPEG 2000, HTJ2K, RLE
- 영상 코덱은 역사적으로 취약점이 많았던 영역입니다. 따라서 다음 세 가지 원칙을 지킵니다.
  - 기본은 검증된 공개 코덱(SOUP)을 **별도 프로세스의 샌드박스**에서 실행하는 것입니다. 디코더의 오류와 종료를 본 프로세스와 분리하여 처리합니다. 파일·네트워크 등 접근 제한의 범위는 플랫폼의 샌드박스와 배포 권한 설정에 따릅니다 [CL-75].
  - safe Salus로 코덱을 다시 구현하는 것은 장기 과제입니다. JPEG 2000처럼 큰 코덱은 적합성 시험과 성능 검증의 부담이 큽니다.
  - 모든 코덱은 CI에서 상시 퍼징(fuzzing)합니다.

## 6.6 3D View Rendering: 좌표계를 타입으로

```salus
import med.geometry.{Lps, Ras};
// Lps는 DICOM의 Left-Posterior-Superior, Ras는 NIfTI·Slicer의 Right-Anterior-Superior 좌표계다(mm).
// 예제에 필요한 다른 공간 마커는 지역에서 선언한다.
struct Voxel;    // (i, j, k) 인덱스 공간
struct World;    // 렌더링 월드
struct Screen;   // 화면 픽셀

let p: Point3<Lps> = slice.position;
let q: Point3<Ras> = nifti.origin;
let d = p.distance(q);                           // ❌ 오류: Point3<Lps>와 Point3<Ras>는 섞을 수 없음 [CL-11] // expect-error: E_SPACE
let q_lps = Affine::<Ras, Lps>::flip_xy() * q;   // ✅ 변환은 명시적으로
let d = p.distance(q_lps);                       // 같은 LPS 좌표계의 두 점 사이 거리를 f64[mm]로 얻는다.
```

`Volume`은 `voxel_to_patient: Affine<Voxel, Lps>`를 가집니다. 이 행렬은 IOP, IPP, Pixel Spacing으로부터 **표준 라이브러리 한 곳에서만** 계산합니다. 앱마다 같은 계산을 중복 구현하다가 좌우·상하가 뒤집히는 사고를 방지하기 위함입니다.

## 6.7 볼륨 구성과 검증

```salus
// doc: roadmap(3D 렌더링, 볼륨 구성 API를 사용한다, Codex)
let (vol, report) = Volume::from_series(&instances, VolumeOptions {
    spacing_tolerance: 0.01[mm], // 슬라이스 간격의 허용 편차도 길이 단위로 전달한다.
    gantry_tilt: TiltPolicy::Resample,           // 기울어진 획득은 명시적으로 처리한다
    ..VolumeOptions::default()
})?;
```

다음 항목을 검사합니다. 실패하면 `Err`를 반환하며, 허용 범위 안의 이상은 `report.warnings`에 담깁니다. [CL-58]

- **슬라이스 정렬**: Instance Number가 아니라 **IPP를 슬라이스 법선에 투영한 값**으로 정렬합니다.
- **간격**: 간격이 균일한지, 누락되거나 중복된 슬라이스가 없는지 검사합니다.
- **기하 정보 일치**: 모든 슬라이스의 방향(IOP), 크기, 픽셀 간격, Frame of Reference UID, Pixel Representation·Bits Stored가 같아야 합니다. 위치 지정용 영상(`LOCALIZER`)은 제외합니다.
- **특수 획득**:
  - 갠트리 틸트(전단)
  - 다중 프레임(Enhanced CT/MR의 Functional Groups)
  - 4D(시간축) 시리즈 분리
- **Modality LUT**: 선형 경로는 `저장값 × Rescale Slope + Rescale Intercept`를 계산합니다. Modality LUT Sequence를 사용하는 경우에는 해당 표를 적용합니다. CT의 단위 판정은 6.1 조건을 적용합니다. [DICOM PS3.3 C.11.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.11.html) · [G3b CT HU 대조 제안](prereg/g3b-ct-hu.ko.md)
- **보간 금지**: 누락된 슬라이스를 **조용히 보간하지 않습니다.** 보간은 호출자가 명시적으로 요청할 때만 수행합니다. [CL-58]

## 6.8 뷰와 렌더링 기능

| 기능 | API |
|---|---|
| 2D 스택 | `StackView` |
| MPR(축상·시상·관상·사선), 크로스헤어 동기화 | `MprView` + `Cursor3D` |
| 슬랩(MIP / MinIP / AvgIP) | `.slab(10.0[mm], Slab::Mip)` |
| 볼륨 렌더링(레이캐스팅, 전달 함수, 조명, 클리핑) | `VolumeView` + `TransferFn` |
| 표면 렌더링(마칭 큐브) | `Surface::isosurface(&vol, 300.0[HU])` |
| 퓨전(PET/CT), SEG·RTSTRUCT 오버레이 | `FusionView`, `.overlay(seg)` |
| 측정(거리·각도·ROI 통계) | `measure::*`(CPU 결정적 경로) |
| 표시 파이프라인 | Modality LUT → VOI LUT(Window/Level 프리셋) → Presentation LUT → P-Value 출력. GSDF(PS3.14)는 교정된 디스플레이가 담당 |

### 측정과 표시 분리

GPU 렌더링 결과는 드라이버와 하드웨어에 따라 부동소수점 값이 달라질 수 있습니다. 따라서 역할을 분리합니다.

- **진단 수치**(거리, HU, ROI 평균, SUV)는 CPU의 결정적 경로(`measure::*`)로만 계산합니다. [CL-68]
- **GPU가 만든 픽셀**은 표시 전용인 `Displayed` 타입입니다. 이 값을 측정 API에 넘기면 타입 오류가 발생합니다 [CL-33].

```salus
// doc: roadmap(3D 렌더링, 표시 픽셀과 측정 입력의 타입을 대조한다, Codex)
let v             = measure::sample(&vol, cursor.position());  // ✅ 결정적. 단위는 Rescale Type이 정한다(RescaledValue)
let px: Displayed = view.pick(mouse);                          // 화면에 보이는 값
let bad = measure::roi_mean(&px);                              // ❌ 오류: Displayed는 측정 입력이 될 수 없음 // expect-error: E_TYPE
```

- 볼륨 구성 경고가 있으면 측정값에 마커(marker)를 붙이고 화면에도 함께 표시합니다. 로그에만 남은 경고는 판독자가 볼 수 없습니다.
- 모든 패널에 환자 식별 정보와 방향 마커(R/L, A/P, S/I)를 표시하는 것이 목표입니다. 오환자 연결이나 좌우 혼동을 화면에서 즉시 알아챌 수 있도록 하기 위함입니다. 현재 API로는 표시 호출을 생략해도 컴파일됩니다. 따라서 이를 끌 수 없도록 강제하는 방법(환자 맥락 타입 상태 등)은 GUI 기반에 착수할 때 확정합니다([08](08-roadmap.ko.md) 8.14).

전체 예제는 [examples/viewer_4panel.sal](../examples/viewer_4panel.sal)에 있습니다. MPR 3면과 3D 뷰, 크로스헤어 연동을 보여 줍니다.

## 6.9 렌더링 백엔드와 셰이더

- **백엔드**: 그래픽 API는 WebGPU 하나로 통일합니다. 데스크톱에서는 검증된 WebGPU 구현체(Dawn 또는 wgpu)를 SOUP로 들여 Vulkan, Metal, Direct3D 12 위에서 구동합니다. 백엔드 네 개를 직접 구현하는 것보다 범위가 훨씬 작습니다.
- **웹 타깃**: `wasm32` + WebGPU로 빌드해 **동일한 코드로 웹 뷰어**를 만드는 것이 목표입니다. 설치가 필요 없는 제로 풋프린트(zero-footprint) 뷰어입니다. 브라우저 주 스레드 같은 UI 실행 모델이 정해지기 전까지는 보장하지 않습니다. 단, 브라우저 출력은 GSDF 교정과 고비트 그레이스케일을 보장하지 않습니다. 따라서 웹 뷰어는 참조·검토용으로 두고, 1차 판독에 사용하려면 디스플레이 교정 근거가 별도로 있어야 합니다.
- **셰이더**:
  - 1단계: WGSL을 소스에 임베드합니다.
  - 2단계: `#[shader]`를 붙인 Salus 부분집합(재귀·동적 할당 없음)을 WGSL로 변환합니다. 플랫폼별 셰이더(SPIR-V/MSL/HLSL)로의 변환은 WebGPU 구현체가 담당합니다.
- **기존 자산**: VTK와 ITK는 C ABI shim으로 감쌉니다. `import cpp`는 장기 로드맵의 과제입니다([08](08-roadmap.ko.md) 8.13). [03](03-safety.ko.md)의 `unsafe` 격리 규칙이 적용됩니다.
- **임베드**: 뷰를 Qt 위젯, 네이티브 창, 웹 캔버스에 넣는 것이 목표입니다. 셋은 이벤트 루프의 소유자가 서로 다릅니다. 따라서 무엇을 지원할지는 GUI 기반의 기술 선택 비교표로 결정합니다([08](08-roadmap.ko.md) 8.14).

## 6.10 인터프리터에서 보이는 것

- **핫 리로드**: 실행 중인 뷰어에서 전달 함수, 프리셋, 셰이더를 수정할 수 있습니다. 색이나 불투명도 곡선을 바꾸면 다음 프레임에 반영됩니다. 이때 전달 함수는 코드가 아니라 데이터(LUT, 제어점)로 다룹니다. 레이캐스팅 샘플마다 인터프리터로 콜백하면 프레임마다 수천만 번 호출되어 실시간 렌더링이 불가능하기 때문입니다.
- **GPU 트레이스**: `--trace=gpu`로 프레임 시간, 패스별 시간, 텍스처 업로드량, GPU 메모리 사용량을 확인합니다.
- **프레임 캡처**: RenderDoc과 연동합니다. "프레임 시간이 33 ms를 넘으면 캡처"처럼 이벤트 중단점을 설정할 수 있습니다. 캡처에는 환자 영상과 화면의 글자가 그대로 들어갈 수 있습니다. 메시지 기록에 사용하는 가명 값 치환만으로는 이 픽셀을 보호할 수 없습니다. 따라서 원시 바이트 덤프와 동일한 규칙을 적용합니다. 기본값은 꺼짐이며, 명시적으로 승인해야 켜지고, 저장할 때 암호화하며 보존 기간을 둡니다. 캡처한 사실은 감사 로그에 기록합니다. GPU 디버깅은 합성 데이터나 비식별 데이터로 수행하는 것을 기본으로 합니다. [CL-66]
- **DIMSE 트레이스**: A-ASSOCIATE 협상 결과(수락된 프레젠테이션 컨텍스트와 전송 구문), DIMSE 명령과 상태 코드를 보여 줍니다.

## 요약: 환자 좌표계 및 볼륨 일관성 불변식

![타입 안전 환자 좌표계: Point3<Lps> vs Point3<Ras>](images/diagrams/pacs-lps-ras.ko.svg)

| 도메인 기본 요소 | 타입 · 연산 | 안전성 불변식 |
|---|---|---|
| 환자 좌표계 | `Point3<Lps>` vs. `Point3<Ras>` | 좌표계 혼용 시 컴파일 오류(`E_SPACE`); 명시적 `Affine::<Ras, Lps>::flip_xy()` 변환 필요 [CL-11] |
| CT 저장값 · HU | 선형 Modality LUT (`Rescale Slope/Intercept`) | 단위 보존; 결정적 CPU 계측(`measure::*`)과 GPU 표시 픽셀(`Displayed`) 분리 [CL-33][CL-68] |
| 볼륨 구성 | `Volume::from_series` (`IPP` 법선 사영 정렬) | 균일 간격·IOP/UID 일관성·갠트리 틸트 검증; 누락 슬라이스 묵시적 보간 금지 [CL-58] |
