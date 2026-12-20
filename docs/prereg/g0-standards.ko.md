# G0 IEC·ISO 설계 근거

> **언어**: [English](g0-standards.md) | **한국어**

> **중요 Pre-Alpha · 규제 한계 안내 (`#480`)**: 이 프로젝트는 **IEC 62304**, **ISO 14971**, **IEC 62366-1**의 **정식 규격 전문(full text)을 확보하지 못했습니다**. 아래 기록된 모든 G0 설계 확인 내용은 **12~39쪽 공개 미리보기 PDF**(목차 및 서두 범위)와 공개 규제 가이던스에만 근거하며 **외부 독립 RA/QA 검토자 0명** 상태에서 작성되었습니다. 자격을 갖춘 RA/QA 검토자가 정식 판본 전문과 조항별 대조를 완료하기 전까지 어떠한 임상·규제·v1 적합성도 주장할 수 없습니다(`#32`).

2026-11-24 확인. 전문 PDF를 공개 경로에서 확보하지 못한 세 표준은 사용자 결정에 따라 이 Markdown으로 G0 설계 확인 자료를 갈음한다. 아래에서 미리보기 본문, 목차, 규제기관 권고 및 Salus 설계 결정을 구분한다. 판정 대상은 설계의 출발점이다. 규격 적합성 및 제품별 적용은 해당 판 전문과 실제 산출물을 RA/QA 및 해당 분야 검토자가 대조해 판단한다.

## IEC 62304 소프트웨어 수명주기

- **판과 직접 근거** · 2006년 제1판에 2015년 AMD1을 포함한 1.1판이다. 미리보기의 최종본 영어 인쇄면 9–10쪽에서 §1과 §2를 확인했다. 의료기기 자체인 소프트웨어와 기기에 내장되거나 필수적인 소프트웨어의 개발·유지보수에 적용한다. 기기 자체의 검증(validation)과 최종 출시는 범위 밖이다. §1.2의 주 2는 내장 소프트웨어의 SOUP 관련 요구를 §8.1.2에 연결한다. §1.4는 안전 등급에 따른 활동과 위험관리 파일 등 문서의 평가를 다루고, §2는 ISO 14971을 날짜 없이 인용한다. 목차에서 §§4.3, 5–9를 확인했다. [IEC 판 정보](https://webstore.iec.ch/en/publication/22794) · [VDE 미리보기 PDF](https://assets.vde-verlag.de/iec-normen/preview-pdf/info_iec62304%7Bed1.1%7Db.pdf) · [FDA 인정 13-79](https://www.accessdata.fda.gov/scripts/cdrh/cfdocs/cfstandards/detail.cfm?standard__identification_no=38829)
- **AMD1에서 직접 확인한 변경분** · 개정문 인쇄면 6–8, 11쪽에서 §3.29의 주가 의료기기 소프트웨어 시스템 전체를 SOUP으로 주장할 수 없다고 명시하고, §4.3이 제조자에게 위해를 기준으로 소프트웨어 시스템 등급을 정하도록 하며, §5.3.5가 Class C의 위험 통제에 필요한 항목 간 분리와 그 효과 확보 방법을 다루는 것을 확인했다. Salus의 코드 재사용 등급 규칙과 실행 중 분리 근거를 구분한다. [iTeh AMD1 미리보기 PDF](https://cdn.standards.iteh.ai/samples/21252/f7905e39d6514a4da0bb6592596afd44/IEC-62304-2006-AMD1-2015.pdf) · [등급 프로파일과 분리](../07-regulatory.ko.md#72-안전-등급-프로파일)
- **제품 구성 요소와 SOUP** · 런타임·감독자·표준 및 의료 라이브러리·조정 CLI는 제품에 포함되는 항목으로 개발 계획과 추적성에 넣는다. 도입한 구성 요소의 이름·버전·공급자, 사용 기능과 실행 환경, 알려진 이상 및 완화책·검증을 추적한다. Salus의 SOUP 목록·SBOM 필드와 안전 매뉴얼은 이 평가에 자료를 공급한다. FDA OTS 권고 §§III.A–D도 사용 기능과 시험 판·결함·위험의 대조를 뒷받침한다. OTS 권고를 근거로 IEC의 SOUP 판정을 대신할 수 없다. SOUP 정의의 전체 문구(§3.29), 구성 요소별 분류 및 §§5.3.3–5.3.4, 7.1.3, 8.1.2의 적용 등급과 항목별 요구는 전문 확인 대상으로 남긴다. [G1 개발 절차](../08-roadmap.ko.md#833-관문) · [Salus SOUP 자료](../07-regulatory.ko.md#74-soup과-sbom) · [FDA OTS 제출 가이던스](https://www.fda.gov/media/71794/download)
- **개발 도구** · 제품에 포함하지 않는 컴파일러·인터프리터에는 고정 판, 명세 적합성 시험, 차등 시험과 이상 목록을 도구 사용 근거로 남긴다. FDA의 2026년 CSA 권고는 의료기기 생산 또는 품질경영시스템에 사용하는 자동화의 용도와 위험에 따른 신뢰 근거를 다룬다. 컴파일러 자격 부여에 대한 별도 결론을 주지 않는다. IEC §5.1.4의 적용 등급 및 계획 항목, 도구 사용과 제품 항목의 정확한 경계는 RA/QA가 전문과 실제 빌드 구성을 대조한다. [Salus 도구 근거](../07-regulatory.ko.md#77-컴파일러-자체에-대한-신뢰) · [FDA CSA 가이던스](https://www.fda.gov/media/188844/download)

## ISO 14971 의료기기 위험 관리

- **판과 직접 근거** · 2019-12 제3판으로 ISO가 2025년에 현행임을 확인했다. 미리보기의 인쇄면 1쪽 §1은 소프트웨어 의료기기를 포함한 제품의 수명주기 전체에서 위해원 식별, 위험 추정·평가, 통제 및 통제 효과의 모니터링을 다룬다. 제조자가 객관적 위험 수용 기준을 정하며 그 기준값을 이 표준에서 제시하지 않는다. §2에는 규범적 인용이 없다. §3 일부와 §§4.4–4.5, 5–10의 목차를 확인했다. [ISO 판 정보와 OBP 미리보기](https://www.iso.org/standard/72704.html) · [iTeh 미리보기 PDF](https://cdn.standards.iteh.ai/samples/72704/121784023c8a4101a1940070b83a55e2/ISO-14971-2019.pdf) · [FDA 인정 5-125](https://www.accessdata.fda.gov/scripts/cdrh/cfdocs/cfstandards/detail.cfm?standard__identification_no=41349)
- **설계 반영과 전문 확인** · 위험관리 계획·파일에 위해원, 위해 상황, 위해, 수용 기준과 통제, 구현·효과 검증, 잔여 위험 및 시판 후 정보를 연결한다. FDA의 소프트웨어 제출 권고도 위험관리 계획·평가·보고와 통제 검증 자료를 다룬다. Salus는 `#[risk_control]`, `#[verifies]`와 `salus trace`로 결정과 시험 근거를 연결한다. 예를 들어 오환자 연결 위험의 환자 재확인과 격리·정정 시험을 함께 추적한다. 링크 존재는 도구가 검사하고, 통제·시험의 적절성 및 제품의 위험 수용은 제품 조직이 판단한다. §§4.4–4.5, 7.2–7.6, 8–10의 세부 요구는 전문 대조 대상이다. [Salus 추적성](../07-regulatory.ko.md#73-추적성) · [영상 게이트웨이 전이표](../../spec/gateway-transitions.md) · [FDA 소프트웨어 제출 가이던스](https://www.fda.gov/regulatory-information/search-fda-guidance-documents/content-premarket-submissions-device-software-functions)

## IEC 62366-1 의료기기 사용적합성 공학

- **판과 직접 근거** · 2015년 제1판, 2016년 정오표 및 2020년 AMD1을 반영한 1.1판이다. 미리보기의 최종본 영어 인쇄면 8쪽 §1은 제조자가 정상 사용에서 올바른 사용과 사용 오류에 따른 안전 위험을 다루는 절차를 설명한다. 비정상 사용은 식별할 수 있으며 이 절차의 평가·완화 범위 밖이다. §2는 ISO 14971:2019를 날짜와 함께 인용한다. 목차에서 §§5.1–5.7의 사용 사양·위해 관련 사용 시나리오·UI 사양·평가 계획, §§5.8–5.9의 형성·총괄 평가를 확인했다. [IEC 판 정보](https://webstore.iec.ch/en/publication/67220) · [VDE 미리보기 PDF](https://assets.vde-verlag.de/iec-normen/preview-pdf/info_iec62366-1%7Bed1.1%7Db.pdf) · [FDA 인정 5-129](https://www.accessdata.fda.gov/scripts/cdrh/cfdocs/cfstandards/detail.cfm?standard__identification_no=41235)
- **설계 반영과 전문 확인** · Salus가 제공하는 `med.ops` CLI의 사용자·환경·과업, 표시와 확인, 배정·해제·정정·일괄 처리의 사용 관련 위험을 사용 사양/UI 사양과 형성 평가에 담는다. 제품 조직에 `usability/`와 안전 매뉴얼로 위험 통제, 형성 평가 결과, 남은 위험을 인계한다. 제품 조직은 CLI를 포함한 최종 사용 흐름의 위해 관련 사용 시나리오와 총괄 평가 범위를 정한다. FDA 개발 가이던스 §§6–9 및 제출 가이던스 §§IV–V는 비구속 보완 근거다. IEC §§4–5의 파일과 평가 계획·방법·산출물의 세부 요구는 전문 대조 대상이다. [운영자 경계](../05-network-hl7.ko.md#57-운영자-경계-api와-기술-경보v1) · [Salus 사용적합성 및 제품 인계](../07-regulatory.ko.md#71-관련-규격과-salus의-접점) · [FDA HF 개발 가이던스](https://www.fda.gov/media/80481/download) · [FDA HF 제출 가이던스](https://www.fda.gov/media/163694/download)

## 열람 범위와 재현

- ISO OBP는 샘플 경로를 제공한다. 한국표준협회에서 세 판에 대응하는 IDT 채택 정보를 확인했다. e나라에서 IEC 부합화 KS 전문은 로그인 및 열람 조건 적용 대상이다. Rosstandart의 세 대응 자료에서 목록은 확인했으나 공개 뷰어에서 본문 페이지를 얻지 못했다. ANSI IBR의 열람 대상은 미 연방 규정에서 인용 편입한 표준 중 포털에서 제공하는 문서다. FDA 인정 목록에서 이 세 판을 확인했으며 해당 기록은 전문을 제공하지 않는다. EU 조화 표준의 개별 접근 요청은 공개 다운로드와 별도 경로다. [KS P IEC 62304](https://www.kssn.net/search/stddetail.do?itemNo=K001010156058) · [KS P ISO 14971](https://www.kssn.net/search/stddetail.do?itemNo=K001010133158) · [KS P IEC 62366-1](https://www.kssn.net/search/stddetail.do?itemNo=K001010133174) · [e나라 열람 안내](https://standard.go.kr/KSCI/personal/stipulationIEC.do) · [Rosstandart IEC 62304](https://protect.gost.ru/gost/details/625bbecd-8dfb-4d77-8070-8ef64bc5bf08) · [Rosstandart ISO 14971](https://protect.gost.ru/gost/details/fc5f8123-88dd-4608-b1d0-aa23526a3b8e) · [Rosstandart IEC 62366-1](https://protect.gost.ru/gost/details/d32f0fdb-b380-4ae6-bb45-8d5c54c03cf5) · [ANSI IBR](https://ibr.ansi.org/) · [EU 집행위원회 공개 접근 분석](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX%3A52026SC0786)
- 미리보기 네 개와 FDA OTS PDF는 저장소 밖에서 내려받아 `shasum -a 256`으로 계산하고 PDF의 문서 판과 페이지를 확인했다. PDF 페이지 수는 표지와 다국어·변경 표시 부분을 포함한다.

| PDF | 페이지 수 | SHA-256 |
|---|---:|---|
| IEC 62304 VDE 미리보기 | 39 | `69df1197d467b1a7d8a4d9a90a07dd0b8ea07fbbaa9aca608af3e94c1d2209ef` |
| IEC 62304 AMD1 iTeh 미리보기 | 15 | `d662188aed5b151d498541d669fbfc3cd3c30d272bb9aaece17e28d5e4f1eb6b` |
| ISO 14971 iTeh 미리보기 | 12 | `5084e53b002c53a8882f30bd9ee6aba18cddbfe0371cf8b771b1542e24da3b5b` |
| IEC 62366-1 VDE 미리보기 | 33 | `a00015ff7735e5f5a14753644b619168f80839246863036c04caa1b3314c45fb` |
| FDA OTS 가이던스 (2023-08) | 20 | `d73d361143cb06234c860b2f025367839304524780681c7d0722d25624aadbf2` |
