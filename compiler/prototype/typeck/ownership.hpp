#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>

#include "syntax.hpp"

namespace salus {

// 타입 검사기가 한 표현식에 대해 확정한 사실 정보다.
// 타입 검사 결과 중 이동 분석에 필요한 사실만 전달한다. 소유 구조체나 그 배열은 경로별로 추적해야 이중 해제를 막을 수 있다.
enum class Mutability : std::uint8_t { Shared = 0, Mutable = 1 };
enum class BorrowKind : std::uint8_t { None = 0, Shared = 1, Mutable = 2 };

enum class CaptureAccess { Read, Mutate, Consume };

struct MoveCapture {
    std::string name;
    bool owned;
};

struct TextLoan {
    enum class Origin { Local, Parameter };
    Origin origin;
    std::size_t index; // 지역값이면 스코프 깊이, 매개변수이면 슬롯 번호다.
    Position position;
    std::string owner;

    bool operator==(const TextLoan&) const = default;
};

struct MoveFacts {
    bool owned;          // 복사 대신 이동하는 값이다.
    bool has_destructor; // 값의 정확한 타입이 소멸자를 선언한 struct다.
    bool diverges;       // 표현식이 내부 never 타입을 가진다.
    bool pattern_exhaustive = false; // 가능한 모든 값이 연관된 조건부 패턴과 일치한다.
    const std::vector<bool>* borrowed_args = nullptr;
    const std::vector<MoveCapture>* captures = nullptr;
    bool assertion = false;
    bool shared_cell_reference = false;
    bool holds_receiver = false; // 인자를 평가하는 동안 수신자를 이동하거나 재할당할 수 없다.
    std::optional<std::int64_t> iterations = std::nullopt; // 배열과 리터럴 i32 범위에 대해 알려져 있다.
    bool user_method = false; // 사용자가 선언한 메서드와 문서용 메서드는 함수 호출로 해석한다.
    const std::vector<TextLoan>* text_loans = nullptr;
    bool reads_text = false;
    BorrowKind borrow_kind = BorrowKind::None;
    bool borrowed_receiver = false;
    bool writes_owned_receiver = false;
    bool exclusive_receiver = false;
    bool awaited_async_call = false; // 직접 기다리는 비동기 호출이라 뒤 인자의 대기 중에도 공유 대여를 유지한다.
    bool constructs_variant = false;
    bool propagates_error = false;
    bool compares_option = false;
    bool constant_value = false;
    CaptureAccess closure_call = CaptureAccess::Read;
    bool consumes_receiver = false;
    bool forwards_mutable_borrow = false;
    const std::vector<bool>* exclusive_structure_args = nullptr;
    bool acquires_lock_guard = false;
    bool returns_sync_guard = false;
    bool err_variant_lock_free = false;
    bool is_slice = false;
    bool slice_from_raw_parts = false;
    bool is_box = false;
    bool box_deref_move = false;
    bool scope_spawn = false;

    bool is_borrowed() const noexcept { return borrow_kind != BorrowKind::None; }
    bool is_exclusive_borrow() const noexcept { return borrow_kind == BorrowKind::Mutable; }
};

struct MoveQueries {
    struct UpdateField {
        std::string_view name;
        bool owned;
    };
    std::function<MoveFacts(const Expr&)> expression;
    std::function<bool(const Pattern&)> variant_pattern;
    std::function<std::vector<UpdateField>(const Expr&)> update_fields;
    std::function<void(std::size_t, CaptureAccess)> parameter_access{};
    std::function<bool(const Pattern&, std::string_view)> pattern_binding_holds_sync_guard{};
    // 대여한 대상의 패턴이 묶은 이름이 대상 안을 가리키는 방식이다. 복사한 스칼라와 str은 Value다.
    // slots는 대상에서 그 자리까지 이름으로 적을 수 있는 튜플 위치다. 변형의 페이로드부터는 적을 수 없다.
    struct PatternView {
        enum class Kind { Value, Reference, Text };
        Kind kind = Kind::Value;
        std::vector<std::string> slots{};
    };
    std::function<PatternView(const Pattern&, std::string_view)> pattern_view{};
    std::function<bool(const Function&, std::size_t)> param_holds_sync_guard{};
    // 지역 `var` 선언이 담는 값이 버리면 안 되는 Result나 소유 퓨처인지 알려 준다.
    // 비어 있으면 재대입 검사를 하지 않는다.
    enum class CheckedValue { None, Result, Future };
    std::function<CheckedValue(const Statement&)> checked_binding{};
};

// 일반 함수나 소멸자 하나에 대한 흐름 민감 아핀 이동 분석이다.
// 첫 번째 정적 오용에서 Diagnostic{pos, "E_MOVE", ...}를 던진다. 읽지 않았을 수 있는
// Result나 소유 퓨처를 담은 지역 `var`에 다시 대입하거나 마지막으로 대입한 값을
// 스코프 끝까지 읽지 않으면 Diagnostic{pos, "E_TYPE", ...}를 던진다.
void check_moves(const Function& fn, const MoveQueries& queries,
                 std::optional<std::size_t> checked_prefix = std::nullopt);

// 보이는 모든 콘솔 바인딩과 거기서 이동된 필드 경로들이다. 집합 안의
// 빈 경로는 바인딩 전체의 이동을 나타낸다.
using BindingMoves = std::map<std::string, std::set<std::vector<std::string>>>;
BindingMoves check_cell_moves(const Statement& cell, const BindingMoves& before,
                              const MoveQueries& queries);

} // namespace salus
