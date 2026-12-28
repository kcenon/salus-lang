// Salus MIR에서 LLVM 16 이상이 읽을 수 있는 텍스트 IR을 생성한다. 포인터는 불투명 포인터로 표현한다.
//
// 모든 MIR 슬롯은 진입 블록의 alloca가 되고, 점프 대상이거나 종결자 뒤에 오는
// 모든 MIR 명령어는 `pcN`이라는 이름의 기본 블록을 시작한다.
// 런타임 검사는 C ABI 런타임을 통해 보고하는 작은 실패 블록으로 분기한다.
// 명령 적중이나 실행 결과의 추적을 요청했을 때만
// 해당 관찰 함수를 선언하고 호출 코드를 생성한다.
//
// 복사 배열은 불투명한 참조 카운트 런타임 핸들(`ptr`)이다. 모든
// 복사 배열 프레임 슬롯은 카운트된 참조 하나(또는 null)를 소유한다. 생성자와
// 배열을 반환하는 호출은 소유한 참조를 대상에 넘겨주며,
// 슬롯이나 셀에서 읽은 값은 빌린 것이므로 저장하기 전에 retain한다.
// 복사 배열 슬롯이 있는 함수는 공유 `exit` 블록을 통해 반환하며, 이 블록은
// (retain된) 반환 값을 저장한 뒤 모든 프레임 참조를
// 해제한다.
//
// 구조체를 선언한 모듈에서는 구조체와 이를 원소로 포함하는 배열이 이동 전용 소유 객체다.
// 이 객체는 salus_owned_* ABI를 사용하며, salus_raise는 Salus 패닉을 C++ 예외로 전달한다.
// 자원을 보유한 함수에서 예외 가능성이 있는 호출은 `invoke`로 내린다.
// 각 호출의 예외 경로는 같은 정리 블록으로 이어진다.
// 여기서 살아 있는 소유자를 할당 역순으로 해제하며, 보호 중인 결과값은 마지막에 해제한다.
// 이어서 복사 가능한 배열을 해제한 뒤 예외 전파를 재개한다.
// 스칼라만 사용하는 모듈은 기존 salus_fail 경로를 사용한다.
//
// 협력 스케줄러(module.tasks)를 사용하는 모듈도 예외 기반 패닉 경로를
// 택한다. 채널과 태스크 스코프는 C ABI 런타임이 관리하는 세션 범위의
// 불투명 i32 핸들이다. 각 spawn 대상은 부모가 저장한 타입 있는 인수를 풀어
// 깊이 1에서 하향된 대상을 호출하는 콜백 `void (ptr box)` 하나를 받는다.
// 이어서 네이티브 진입점은 매개변수 없는 루트 썽크를 salus_tasks_main에
// 넘기며, salus_tasks_main은 스케줄, 태스크 적중 훅과 최종 결과 훅을
// 소유한다.
//
// 시간 제한 스코프, 가상 시계와 원자 셀(불투명 i32 핸들)은 일반 C ABI
// 호출이다. 공유 스케줄러가 이들의 적중을 기록하고 seq_cst 순서를
// 제공한다. 만료와 취소 폴링은 예외를 던지지 않으며, 설정되어 있으면 대상으로
// 분기하고 그렇지 않으면 새 블록에서 계속한다. CancelReturn은
// 프레임의 복사 배열을 해제하고 일반 반환 적중 없이 0 값을
// 반환한다.
//
// 공간 점은 insertvalue/extractvalue로 만들고 읽는 인라인 `[3 x double]`
// 값(24바이트, 정렬 8)이다. 아핀 변환은 상태 없는 i1 표지(항상 false)다.
// 거리는 C ABI salus_hypot3을 호출한다.
//
// Text, Phi, PatientId 값은 런타임 텍스트 헤더를 가리키는 `ptr` 핸들이다.
// 헤더 구조는 { i64 references, ptr bytes, i64 size }다.
// 문자열 리터럴의 상수 헤더는 공유 바이트 배열을 가리키며 references = 0으로 수명 제한이 없음을 표시한다.
// 검사를 마친 f-문자열(Op::Format)을 사용하는 모듈은 참조 횟수를 세는 동적 텍스트도 다룬다.
// 이 모듈에서는 패닉을 예외로 전달한다. 텍스트 프레임 슬롯의 수명 규칙은 복사 가능한 배열과 같다.
// 슬롯을 null로 초기화하고 빌린 값을 저장할 때 참조를 하나 얻는다.
// 함수 종료, 취소, 예외 처리 때 참조를 놓는다. 다른 모듈은 수명 제한이 없는 리터럴을 빌려 사용하므로
// 텍스트 참조 횟수를 조정할 필요가 없다.
// 포맷 결과는 salus_format_new와 salus_format_append로 만든다.
// 각 피연산자에 대해 검사한 슬롯 주소와 정적으로 결정한 표시 종류를 함께 전달한다.
// 조립 중인 텍스트를 프레임 슬롯에 두므로 예외가 발생해도 정리된다.
//
// 텍스트 내장 함수 io::read_line과 text::field도 소유된 동적 텍스트를
// 만들므로 Op::Format과 같은 계수 텍스트 규율을 활성화한다. 이들의
// 피연산자는 정확히 str 슬롯이며(보호 텍스트는 절대 허용하지 않는다), 왼쪽에서
// 오른쪽으로 로드되어 C ABI 호출 동안 빌려진다. read_line은
// 실패 시 null을 반환하고 호출 지점이 런타임 패닉을 일으킨다.

#include "mir.hpp"
#include "mir_verify.hpp"
#include "live_io.hpp"
#include "mir_llvm_support.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "schedule_path.hpp"

#include "mir_llvm_internal.hpp"
#include "mir_verify.hpp"
#include "live_io.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "schedule_path.hpp"
#include "replay_fingerprint.hpp"
#include "units.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir::llvm_codegen {

using namespace llvm_detail;

int repl_value_field(const Module& module, Type type) {
    if (module.owns(type)) return 5;
    if (is_text_like(type)) return 1;
    if (type == Type::F64) return 2;
    if (is_point(type)) return 3;
    if (is_array(type)) return 4;
    return 0;
}

bool repl_widen_bit(Type type) {
    return type == Type::Bool || is_affine(type);
}

std::string repl_value_type(Type type) {
    return repl_widen_bit(type) ? "i32" : llvm_type(type);
}


void FunctionEmitter::instruction(const Instruction& ins) {
    switch (ins.op) {
    case Op::Integer:
        if (slot_type(ins.dst) == Type::RawPtr) {
            store(ins.dst, Type::RawPtr,
                  ins.integer == 0 ? std::string("null")
                                   : ("inttoptr (i64 " + std::to_string(ins.integer) + " to ptr)"));
        } else {
            store(ins.dst, slot_type(ins.dst), std::to_string(ins.integer));
        }
        return;
    case Op::Float:
        if (slot_type(ins.dst) == Type::F32) {
            if (!std::isfinite(ins.number32))
                fail(ins.pos, "numeric overflow: the numeric literal is not a finite f32");
            else
                store(ins.dst, Type::F32, float32_bits(ins.number32));
            return;
        }
        if (!std::isfinite(ins.number)) {
            fail(ins.pos, "numeric overflow: the numeric literal is not a finite f64");
            return;
        }
        store(ins.dst, Type::F64, double_bits(ins.number));
        return;
    case Op::ExplicitNonfinite:
        if (slot_type(ins.dst) == Type::F32) store(ins.dst, Type::F32, float32_bits(ins.number32));
        else store(ins.dst, Type::F64, double_bits(ins.number));
        return;
    case Op::FloatMin:
    case Op::FloatMax:
        float_bound(ins);
        return;
    case Op::FloatIsNan: {
        const auto value = load(arg(ins, 0));
        const auto result = temp();
        line(result + " = fcmp uno double " + value + ", " + value);
        store(ins.dst, Type::Bool, result);
        return;
    }
    case Op::FloatIsFinite:
        store(ins.dst, Type::Bool, finite_f64(load(arg(ins, 0))));
        return;
    case Op::Boolean:
        store(ins.dst, Type::Bool, ins.integer != 0 ? "true" : "false");
        return;
    case Op::String:
        if (ctx_.repl) {
            // 결과가 공유 라이브러리의 리터럴보다 오래 살 수 있으므로 호스트가 소유하는 값으로 복사한다.
            const auto value = throwing_call("ptr", "@salus_repl_text_literal",
                "ptr " + ctx_.pool.bytes(ins.text) + ", i64 " + std::to_string(ins.text.size()));
            assign(ins.dst, Type::Text, value, true);
        } else {
            // 불멸 리터럴 헤더이므로 소유권 이전은 아무 일도 하지 않는다.
            assign(ins.dst, Type::Text, ctx_.pool.text(ins.text), true);
        }
        return;
    case Op::Format:
        format(ins);
        return;
    case Op::LiveIo:
        live_call(ins);
        return;
    case Op::ReadLine:
        text_call(ins, "@salus_read_line", ctx_.runtime.read_line, Type::Text, {});
        return;
    case Op::TextField:
        text_call(ins, "@salus_text_field", ctx_.runtime.text_field, Type::Text, {Type::Text, Type::Text, Type::I32});
        return;
    case Op::TextFieldCount:
        text_call(ins, "@salus_text_field_count", ctx_.runtime.text_field_count, Type::I32, {Type::Text, Type::Text});
        return;
    case Op::TextByteLen:
        text_call(ins, "@salus_text_byte_len", ctx_.runtime.text_byte_len, Type::I32, {Type::Text});
        return;
    case Op::TextContainsOnly:
        text_call(ins, "@salus_text_contains_only", ctx_.runtime.text_contains_only, Type::Bool, {Type::Text, Type::Text});
        return;
    case Op::TextTrim:
        text_call(ins, "@salus_text_trim", ctx_.runtime.text_trim, Type::Text, {Type::Text});
        return;
    case Op::TextContains:
        text_call(ins, "@salus_text_contains", ctx_.runtime.text_contains, Type::Bool, {Type::Text, Type::Text});
        return;
    case Op::TextStartsWith:
        text_call(ins, "@salus_text_starts_with", ctx_.runtime.text_starts_with, Type::Bool, {Type::Text, Type::Text});
        return;
    case Op::TextEndsWith:
        text_call(ins, "@salus_text_ends_with", ctx_.runtime.text_ends_with, Type::Bool, {Type::Text, Type::Text});
        return;
    case Op::TextReplace:
        text_call(ins, "@salus_text_replace", ctx_.runtime.text_replace, Type::Text, {Type::Text, Type::Text, Type::Text});
        return;
    case Op::TextByteAt:
        text_call(ins, "@salus_text_byte_at", ctx_.runtime.text_byte_at, Type::I32, {Type::Text, Type::I32});
        return;
    case Op::TextSlice:
        text_call(ins, "@salus_text_slice", ctx_.runtime.text_slice, Type::Text, {Type::Text, Type::I32, Type::I32});
        return;
    case Op::TextIndexOf:
        text_call(ins, "@salus_text_index_of", ctx_.runtime.text_index_of, Type::I32, {Type::Text, Type::Text});
        return;
    case Op::CodeValid: {
        ctx_.runtime.text_valid_code = true;
        const Index text_slot = arg(ins, 0);
        if (slot_type(text_slot) != Type::Text) invalid("code valid operand type mismatch");
        const std::string raw = temp();
        line(raw + " = call i32 @salus_text_valid_code(ptr " + load(text_slot) + ", i32 " +
             std::to_string(ins.integer) + ")");
        const std::string flag = temp();
        line(flag + " = icmp ne i32 " + raw + ", 0");
        store(ins.dst, Type::Bool, flag);
        return;
    }
    case Op::IntUnitConvertOk:
    case Op::IntUnitConvertValue: {
        const bool value_op = ins.op == Op::IntUnitConvertValue;
        if (ins.args.size() != 1 && ins.args.size() != 2)
            invalid("invalid integer unit conversion operands");
        const Index src = arg(ins, 0);
        const Type src_type = slot_type(src);
        if (src_type != Type::I32 && src_type != Type::I64)
            invalid("invalid integer unit conversion source type");
        if (value_op ? (slot_type(ins.dst) != src_type) : (slot_type(ins.dst) != Type::Bool))
            invalid("invalid integer unit conversion destination type");
        const bool round = ins.args.size() == 2;
        if (round && slot_type(arg(ins, 1)) != Type::I32)
            invalid("invalid rounding mode type");
        const bool is_i64 = src_type == Type::I64;
        if (is_i64) (round ? ctx_.runtime.i64_round_convert : ctx_.runtime.i64_checked_convert) = true;
        else (round ? ctx_.runtime.i32_round_convert : ctx_.runtime.i32_checked_convert) = true;
        const std::string callee = is_i64
            ? (round ? "@salus_i64_round_convert" : "@salus_i64_checked_convert")
            : (round ? "@salus_i32_round_convert" : "@salus_i32_checked_convert");
        const std::string val_ty = is_i64 ? "i64" : "i32";
        std::string call_args = val_ty + " " + load(src) +
            ", i64 " + std::to_string(static_cast<std::int64_t>(ins.unit_ratio_num)) +
            ", i64 " + std::to_string(static_cast<std::int64_t>(ins.unit_ratio_den)) +
            ", i32 " + std::to_string(static_cast<std::int32_t>(ins.integer));
        if (round) call_args += ", i32 " + load(arg(ins, 1));
        call_args += ", ptr " + (value_op ? slot_name(ins.dst) : std::string("null"));
        const std::string raw = temp();
        line(raw + " = call i32 " + callee + "(" + call_args + ")");
        if (!value_op) {
            const std::string flag = temp();
            line(flag + " = icmp ne i32 " + raw + ", 0");
            store(ins.dst, Type::Bool, flag);
        }
        return;
    }
    case Op::TextParseIntOk: {
        ctx_.runtime.text_parse_int_ok = true;
        const Index text_slot = arg(ins, 0);
        if (slot_type(text_slot) != Type::Text) invalid("text parse operand type mismatch");
        const std::string raw = temp();
        line(raw + " = call i32 @salus_text_parse_int_ok(ptr " + load(text_slot) + ", i32 " +
             std::to_string(ins.integer) + ")");
        const std::string flag = temp();
        line(flag + " = icmp ne i32 " + raw + ", 0");
        store(ins.dst, Type::Bool, flag);
        return;
    }
    case Op::TextParseIntValue: {
        ctx_.runtime.text_parse_int_value = true;
        const Index text_slot = arg(ins, 0);
        if (slot_type(text_slot) != Type::Text) invalid("text parse operand type mismatch");
        const std::string raw = temp();
        line(raw + " = call i64 @salus_text_parse_int_value(ptr " + load(text_slot) + ", i32 " +
             std::to_string(ins.integer) + ")");
        const Type target = slot_type(ins.dst);
        if (target == Type::I64) {
            store(ins.dst, target, raw);
        } else if (target == Type::F32) {
            const std::string bits = temp();
            line(bits + " = trunc i64 " + raw + " to i32");
            const std::string fp = temp();
            line(fp + " = bitcast i32 " + bits + " to float");
            store(ins.dst, target, fp);
        } else {
            const std::string narrowed = temp();
            line(narrowed + " = trunc i64 " + raw + " to " + llvm_type(target));
            store(ins.dst, target, narrowed);
        }
        return;
    }
    case Op::Copy:
    case Op::Bind:
        copy(ins);
        return;
    case Op::Unary:
        unary(ins);
        return;
    case Op::Binary:
        binary(ins);
        return;
    case Op::ToFloat: {
        const Index src = arg(ins, 0);
        const Type source = slot_type(src);
        const Type target = slot_type(ins.dst);
        if (target == Type::F32) {
            if (source != Type::I8 && source != Type::I16 && source != Type::U8 && source != Type::U16)
                invalid("ToFloat to f32 requires i8, i16, u8 or u16");
        } else if (target != Type::F64 ||
                   ((!is_signed_integer(source) || source == Type::I64) &&
                    (!is_unsigned_integer(source) || source == Type::U64 || source == Type::USize) &&
                    source != Type::F32)) {
            invalid("ToFloat requires an integer or f32 operand");
        }
        const std::string value = load(src);
        const std::string result = temp();
        const std::string opcode = source == Type::F32 ? "fpext"
                                 : is_signed_integer(source) ? "sitofp" : "uitofp";
        line(result + " = " + opcode + " " +
             llvm_type(source) + ' ' + value + " to " + llvm_type(target));
        store(ins.dst, target, result);
        return;
    }
    case Op::WidenSigned: {
        const Index src = arg(ins, 0);
        const Type source = slot_type(src);
        const Type target = slot_type(ins.dst);
        const bool valid =
            (source == Type::I8 && (target == Type::I16 || target == Type::I32 || target == Type::I64)) ||
            (source == Type::I16 && (target == Type::I32 || target == Type::I64)) ||
            (source == Type::I32 && target == Type::I64);
        if (!valid)
            invalid("expected lossless signed integer widening");
        const std::string value = load(src);
        const std::string result = temp();
        line(result + " = sext " + llvm_type(source) + ' ' + value + " to " + llvm_type(target));
        store(ins.dst, target, result);
        return;
    }
    case Op::WidenUnsigned: {
        const Type target = slot_type(ins.dst);
        store(ins.dst, target, extend_unsigned(arg(ins, 0), target));
        return;
    }
    case Op::NarrowI32U8: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::I32 || slot_type(ins.dst) != Type::U8)
            invalid("expected i32-to-byte narrowing");
        const std::string value = load(src);
        const std::string result = temp();
        line(result + " = trunc i32 " + value + " to i8");
        store(ins.dst, Type::U8, result);
        return;
    }
    case Op::Scale:
        scale(ins);
        return;
    case Op::ScaleI32: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::I32 || slot_type(ins.dst) != Type::I32 ||
            ins.integer <= 0 || ins.integer > i32_unit_scale_limit) invalid("invalid i32 unit scale");
        const std::string value = load(src);
        const std::string wide = temp();
        const std::string product = temp();
        line(wide + " = sext i32 " + value + " to i64");
        line(product + " = mul nsw i64 " + wide + ", " + std::to_string(ins.integer));
        store(ins.dst, Type::I32, checked_i32(product, ins.pos, "i32 unit conversion overflow"));
        return;
    }
    case Op::ScaleI64: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::I64 || slot_type(ins.dst) != Type::I64 ||
            ins.i64_scale == 0 || ins.i64_scale > i64_unit_scale_limit) invalid("invalid i64 unit scale");
        const std::string value = load(src);
        const std::string wide = temp();
        const std::string product = temp();
        const std::string result = temp();
        const std::string back = temp();
        const std::string ok = temp();
        line(wide + " = sext i64 " + value + " to i128");
        line(product + " = mul nsw i128 " + wide + ", " + std::to_string(ins.i64_scale));
        line(result + " = trunc i128 " + product + " to i64");
        line(back + " = sext i64 " + result + " to i128");
        line(ok + " = icmp eq i128 " + back + ", " + product);
        check(ok, ins.pos, "panic.integer-overflow", "i64 unit conversion overflow");
        store(ins.dst, Type::I64, result);
        return;
    }
    case Op::DurationFromSeconds: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::F64 || slot_type(ins.dst) != Type::I64)
            invalid("invalid Duration conversion types");
        ctx_.runtime.duration_from_seconds = true;
        const std::string seconds = load(src);
        const std::string status = temp();
        const std::string finite = temp();
        const std::string in_range = temp();
        line(status + " = call i32 @salus_duration_from_secs(double " + seconds + ", ptr " + slot_name(ins.dst) + ")");
        line(finite + " = icmp ne i32 " + status + ", " + std::to_string(static_cast<int>(DurationError::NonFinite)));
        check(finite, ins.pos, "panic.float-overflow", duration_error(DurationError::NonFinite));
        line(in_range + " = icmp eq i32 " + status + ", 0");
        check(in_range, ins.pos, "panic.integer-overflow", duration_error(DurationError::Overflow));
        return;
    }
    case Op::Protect: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::Text) {
            invalid("Protect operand must be text");
        }
        assign(ins.dst, Type::Phi, load(src), false); // 빌린 텍스트를 공유한다.
        return;
    }
    case Op::Reveal: {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::Phi) {
            invalid("Reveal operand must be Phi");
        }
        assign(ins.dst, Type::Text, load(src), false);
        return;
    }
    case Op::MakeRange: case Op::RangeHasNext: case Op::RangeTake:
        range(ins);
        return;
    case Op::MakeArray:
    case Op::RepeatArray:
        make_array(ins);
        return;
    case Op::IndexArray: case Op::TakeElement:
        index_array(ins);
        return;
    case Op::ArraySet:
        array_set(ins);
        return;
    case Op::ArrayDetach:
        array_detach(ins);
        return;
    case Op::MakeSlice:
        make_slice(ins);
        return;
    case Op::SliceLen:
        slice_len(ins);
        return;
    case Op::SliceIndex:
        slice_index(ins);
        return;
    case Op::SliceSet:
        slice_set(ins);
        return;
    case Op::MakeStruct:
        make_struct(ins);
        return;
    case Op::ArcWrap: case Op::ArcClone: case Op::ArcBorrow: {
        const Index src = arg(ins, 0);
        const Type type = slot_type(ins.dst);
        ctx_.runtime.arc = true;
        if (ins.op == Op::ArcBorrow) {
            const std::string box = temp();
            line(box + " = call ptr @salus_arc_borrow(ptr " + load(src) + ")");
            store(ins.dst, type, box);
        } else {
            forbid_class_c_alloc(ins.pos, ins.op == Op::ArcWrap ? "Arc::new" : "Arc::clone");
            const auto operation = ins.op == Op::ArcWrap ? "@salus_arc_wrap" : "@salus_arc_clone";
            const std::string handle = throwing_call("ptr", operation, "ptr " + load(src));
            if (ins.op == Op::ArcWrap) clear(src);
            place_owned(ins.dst, type, handle);
        }
        return;
    }
    case Op::VecLen:
    case Op::VecPush:
    case Op::VecSet:
    case Op::VecElement:
    case Op::VecIndex:
    case Op::VecRemove:
    case Op::VecSwapRemove:
    case Op::VecRetainKeep:
    case Op::VecRetainReject:
    case Op::VecRetainFinish:
        vector_operation(ins);
        return;
    case Op::Field:
    case Op::TakeField:
        field(ins);
        return;
    case Op::StoreField:
        store_field(ins);
        return;
    case Op::Drop:
        drop(ins);
        return;
    case Op::ChannelNew:
        ctx_.runtime.channel_new = true;
        task_call(ins, "@salus_channel_new", Type::Channel, {Type::I32});
        return;
    case Op::Send:
        emit_channel_send(ins);
        return;
    case Op::Receive:
        emit_channel_recv(ins);
        return;
    case Op::ScopeOpen:
        ctx_.runtime.scope_open = true;
        task_call(ins, "@salus_scope_open", Type::TaskScope, {});
        return;
    case Op::ScopeJoin:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_join", ctx_.runtime.coro_req_join, Type::Unit,
                          {Type::TaskScope});
        } else {
            ctx_.runtime.scope_join = true;
            task_call(ins, "@salus_scope_join", Type::Unit, {Type::TaskScope});
        }
        return;
    case Op::NextJob:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_next_job", ctx_.runtime.coro_req_next_job, Type::I32,
                          {Type::TaskScope});
        } else {
            ctx_.runtime.job_next = true;
            task_call(ins, "@salus_job_next", Type::I32, {Type::TaskScope});
        }
        return;
    case Op::TimedOpen:
        ctx_.runtime.timed_open = true;
        task_call(ins, "@salus_timed_open", Type::TaskScope, {Type::I32});
        return;
    case Op::ScopeClose:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_close", ctx_.runtime.coro_req_close, Type::Bool,
                          {Type::TaskScope});
        } else {
            ctx_.runtime.scope_close = true;
            task_call(ins, "@salus_scope_close", Type::Bool, {Type::TaskScope});
        }
        return;
    case Op::ClockNow:
        ctx_.runtime.clock_now = true;
        task_call(ins, "@salus_clock_now", Type::I32, {});
        return;
    case Op::SleepUntil:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_sleep", ctx_.runtime.coro_req_sleep, Type::Unit,
                          {Type::I32});
        } else {
            ctx_.runtime.sleep_until = true;
            task_call(ins, "@salus_sleep_until", Type::Unit, {Type::I32});
        }
        return;
    case Op::CellAddress:
        store(ins.dst, Type::CellRef, ins.target == none ? slot_name(ins.args.at(0)) :
            owned_cell(load(ins.args.at(0)), std::to_string(ins.target)));
        return;
    case Op::CellRead: {
        const Type elem = slot_type(ins.dst);
        const std::string addr = load(ins.args.at(0));
        const std::string value = temp();
        line(value + " = load " + val_llvm_type(elem) + ", ptr " + addr);
        if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, value);
        else assign(ins.dst, elem, value, false);
        return;
    }
    case Op::CellWrite: {
        const Type elem = slot_type(ins.args.at(1));
        const bool boxed_owned = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
        const std::string addr = load(ins.args.at(0));
        std::string old;
        if (boxed_owned || is_counted(elem)) {
            old = temp();
            line(old + " = load ptr, ptr " + addr);
        }
        const std::string next = load_value(ins.args.at(1));
        if (is_counted(elem)) retain(next, elem);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
        if (boxed_owned) {
            clear(ins.args.at(1));
            drop_owned(old);
        } else if (is_counted(elem)) {
            release(old, elem);
        }
        return;
    }
    case Op::CellSwap: {
        const Type elem = slot_type(ins.dst);
        const bool boxed_owned = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
        const std::string addr = load(arg(ins, 0));
        const std::string old = temp();
        line(old + " = load " + val_llvm_type(elem) + ", ptr " + addr);
        const std::string next = load_value(ins.args.at(1));
        if (is_counted(elem)) retain(next, elem);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
        if (boxed_owned) clear(ins.args.at(1));
        if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, old);
        else if (boxed_owned) place_owned(ins.dst, elem, old);
        else assign(ins.dst, elem, old, true);
        return;
    }
    case Op::RefAddress:
        ref_address(ins);
        return;
    case Op::RefField:
        ref_field(ins);
        return;
    case Op::RefIndex:
        ref_index(ins);
        return;
    case Op::RefRead:
        ref_read(ins);
        return;
    case Op::RefWrite:
        ref_write(ins);
        return;
    case Op::RawPtrFromRef:
        raw_ptr_from_ref(ins);
        return;
    case Op::RawPtrNull:
        if (ins.dst != none) store(ins.dst, Type::RawPtr, "null");
        return;
    case Op::RawPtrIsNull: {
        const std::string p = load(arg(ins, 0));
        const std::string res = temp();
        line(res + " = icmp eq ptr " + p + ", null");
        store(ins.dst, Type::Bool, res);
        return;
    }
    case Op::RawPtrRead:
        raw_ptr_read(ins);
        return;
    case Op::RawPtrWrite:
        raw_ptr_write(ins);
        return;
    case Op::SliceFromRawParts:
        slice_from_raw_parts(ins);
        return;
    case Op::FnRef:
        fn_ref(ins);
        return;
    case Op::CallIndirect:
        call_indirect(ins);
        return;
    case Op::MutexNew:
    case Op::RwLockNew:
        emit_sync_new(ins);
        return;
    case Op::MutexIsPoisoned:
    case Op::RwLockIsPoisoned: {
        const bool is_mtx = ins.op == Op::MutexIsPoisoned;
        if (is_mtx) ctx_.runtime.sync_mutex = true;
        else ctx_.runtime.sync_rwlock = true;
        const std::string raw = temp();
        line(raw + " = call i32 " + std::string(is_mtx ? "@salus_mutex_is_poisoned" : "@salus_rwlock_is_poisoned") +
             "(ptr " + load(arg(ins, 0)) + ")");
        const std::string b = temp();
        line(b + " = icmp ne i32 " + raw + ", 0");
        store(ins.dst, Type::Bool, b);
        return;
    }
    case Op::MutexClearPoison:
    case Op::RwLockClearPoison: {
        const bool is_mtx = ins.op == Op::MutexClearPoison;
        if (is_mtx) ctx_.runtime.sync_mutex = true;
        else ctx_.runtime.sync_rwlock = true;
        line("call void " + std::string(is_mtx ? "@salus_mutex_clear_poison" : "@salus_rwlock_clear_poison") +
             "(ptr " + load(arg(ins, 0)) + ")");
        return;
    }
    case Op::MutexLock:
    case Op::MutexTryLock:
    case Op::MutexIntoInner:
    case Op::RwLockRead:
    case Op::RwLockTryRead:
    case Op::RwLockWrite:
    case Op::RwLockTryWrite:
    case Op::RwLockIntoInner:
        emit_sync_acquire(ins);
        return;
    case Op::GuardGet:
    case Op::GuardSet:
    case Op::GuardReplace:
        emit_guard_op(ins);
        return;
    case Op::SecretNew: {
        forbid_class_c_alloc(ins.pos, "Secret::new");
        ctx_.runtime.secret_ops = true;
        const Index src = arg(ins, 0);
        const Type src_t = slot_type(src);
        std::string obj;
        if (src_t == Type::Text) {
            obj = temp();
            line(obj + " = call ptr @salus_secret_from_text(ptr " + load(src) + ", i32 " +
                 std::to_string(ins.integer != 0 ? 1 : 0) + ")");
        } else if (src_t.kind == Type::Struct) {
            const std::string moved = load(src);
            clear(src);
            obj = temp();
            line(obj + " = call ptr @salus_secret_from_bytes(ptr " + moved + ")");
        } else if (src_t.kind == Type::Array) {
            const std::int32_t arr_len = shape_of(ctx_.module, src_t).length;
            if (ctx_.unboxed.is_unboxed_array(src_t)) {
                const std::string tmp_ptr = "%secret.tmp." + std::to_string(current_pc_);
                const std::string arr_ty = ctx_.unboxed.val_type(src_t);
                const std::string loaded = temp();
                line(loaded + " = load " + arr_ty + ", ptr " + unboxed_ptr(src));
                line("store " + arr_ty + ' ' + loaded + ", ptr " + tmp_ptr);
                obj = temp();
                line(obj + " = call ptr @salus_secret_from_raw(ptr " + tmp_ptr + ", i64 " +
                     std::to_string(arr_len) + ")");
            } else {
                obj = temp();
                line(obj + " = call ptr @salus_secret_from_u8_array(ptr " + load(src) + ", i32 " +
                     std::to_string(arr_len) + ")");
            }
        } else {
            const std::string tmp_ptr = "%secret.tmp." + std::to_string(current_pc_);
            const std::string val = load(src);
            line("store " + llvm_type(src_t) + ' ' + val + ", ptr " + tmp_ptr);
            const std::int64_t byte_size =
                (src_t == Type::I8 || src_t == Type::U8) ? 1 :
                (src_t == Type::I16 || src_t == Type::U16) ? 2 :
                (src_t == Type::I32 || src_t == Type::U32) ? 4 : 8;
            obj = temp();
            line(obj + " = call ptr @salus_secret_from_raw(ptr " + tmp_ptr + ", i64 " +
                 std::to_string(byte_size) + ")");
        }
        place_owned(ins.dst, slot_type(ins.dst), obj);
        return;
    }
    case Op::SecretCtEq: {
        ctx_.runtime.secret_ops = true;
        const std::string r = temp();
        line(r + " = call i32 @salus_secret_ct_eq(ptr " + load(arg(ins, 0)) + ", ptr " + load(arg(ins, 1)) + ")");
        const std::string b = temp();
        line(b + " = icmp ne i32 " + r + ", 0");
        store(ins.dst, Type::Bool, b);
        return;
    }
    case Op::SecretByteLen: {
        ctx_.runtime.secret_ops = true;
        const std::string r = temp();
        line(r + " = call i32 @salus_secret_byte_len(ptr " + load(arg(ins, 0)) + ")");
        store(ins.dst, Type::I32, r);
        return;
    }
    case Op::SecretTryMlock: {
        ctx_.runtime.secret_ops = true;
        const std::string r = temp();
        line(r + " = call i32 @salus_secret_try_mlock(ptr " + load(arg(ins, 0)) + ")");
        const std::string b = temp();
        line(b + " = icmp ne i32 " + r + ", 0");
        store(ins.dst, Type::Bool, b);
        return;
    }
    case Op::PatientIdNew: {
        ctx_.runtime.patient_id_ops = true;
        const std::string res = temp();
        line(res + " = call ptr @salus_patient_id_normalize(ptr " + load(arg(ins, 0)) + ")");
        assign(ins.dst, Type::PatientId, res, true);
        return;
    }
    case Op::PatientIdEq: {
        ctx_.runtime.patient_id_ops = true;
        const std::string r = temp();
        line(r + " = call i32 @salus_patient_id_ct_eq(ptr " + load(arg(ins, 0)) + ", ptr " + load(arg(ins, 1)) + ")");
        const std::string b = temp();
        line(b + " = icmp ne i32 " + r + ", 0");
        store(ins.dst, Type::Bool, b);
        return;
    }
    case Op::PatientIdIsEmpty: {
        ctx_.runtime.patient_id_ops = true;
        const std::string r = temp();
        line(r + " = call i32 @salus_patient_id_is_empty(ptr " + load(arg(ins, 0)) + ")");
        const std::string b = temp();
        line(b + " = icmp ne i32 " + r + ", 0");
        store(ins.dst, Type::Bool, b);
        return;
    }
    case Op::AtomicNew:
        ctx_.runtime.atomic_new = true;
        task_call(ins, "@salus_atomic_new", Type::Atomic, {Type::I32});
        return;
    case Op::AtomicLoad:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_load", ctx_.runtime.coro_req_load, Type::I32, {Type::Atomic});
        } else {
            ctx_.runtime.atomic_load = true;
            task_call(ins, "@salus_atomic_load", Type::I32, {Type::Atomic});
        }
        return;
    case Op::AtomicStore:
        if (coroutine_) {
            coro_task_req(ins, "@salus_coro_req_store", ctx_.runtime.coro_req_store, Type::Unit,
                          {Type::Atomic, Type::I32});
        } else {
            ctx_.runtime.atomic_store = true;
            task_call(ins, "@salus_atomic_store", Type::Unit, {Type::Atomic, Type::I32});
        }
        return;
    case Op::JumpExpired:
    case Op::JumpCancelled:
        poll_jump(ins);
        return;
    case Op::CancelReturn:
        cancel_return(ins);
        return;
    case Op::Spawn: case Op::SpawnJob:
        spawn(ins);
        return;
    case Op::Supervise:
        supervise(ins);
        return;
    case Op::MakePoint:
        make_point(ins);
        return;
    case Op::AffineFlip:
        affine_flip(ins);
        return;
    case Op::ApplyAffine:
        apply_affine(ins);
        return;
    case Op::Distance:
        distance(ins);
        return;
    case Op::ExternCall:
        emit_extern_call(ins);
        return;
    case Op::Call:
        call(ins);
        return;
    case Op::Print:
        print(ins);
        return;
    case Op::Audit:
        emit_audit(ins);
        return;
    case Op::DevBreakpointIf:
    case Op::DevTrace:
        // 인자 식은 이미 평가되어 부작용과 평가 순서가 AST/MIR와 일치한다.
        // 네이티브 실행에서는 디버거 훅을 방출하지 않는다(docs/02-syntax.md §2.14).
        return;
    case Op::Guard:
        guard(ins);
        return;
    case Op::Branch:
        branch(ins);
        return;
    case Op::Jump:
        line("br label %" + pc_label(ins.target));
        open_ = false;
        return;
    case Op::Return:
        ret(ins);
        return;
    case Op::Unreachable:
        line("unreachable");
        open_ = false;
        return;
    case Op::Site: // 일반 하향은 디버그 지점을 절대 생성하지 않는다.
        invalid("debug-lowered MIR cannot be compiled");
    }
    invalid("unknown instruction");
}

void FunctionEmitter::guard(const Instruction& ins) {
    const Index cond = arg(ins, 0);
    if (slot_type(cond) != Type::Bool) {
        invalid("guard condition must be bool");
    }
    std::string panic;
    std::string message;
    if (ins.text == "pre") {
        panic = "panic.pre";
        message = "precondition failed in `" + fn_.name + "`";
    } else if (ins.text == "post") {
        panic = "panic.post";
        message = "postcondition failed in `" + fn_.name + "`";
    } else if (ins.text == "assert") {
        panic = "panic.assert";
        message = "assertion failed";
    } else if (ins.text == "bounded") {
        panic = "panic.bounded";
        message = "bounded loop exceeded iteration limit " + std::to_string(ins.integer);
    } else {
        invalid("unknown guard kind `" + ins.text + "`");
    }
    check(load(cond), ins.pos, panic, message);
}

void FunctionEmitter::branch(const Instruction& ins) {
    const Index cond = arg(ins, 0);
    if (slot_type(cond) != Type::Bool) {
        invalid("branch condition must be bool");
    }
    const std::string value = load(cond);
    if (!ctx_.hits) {
        line("br i1 " + value + ", label %" + pc_label(ins.target) + ", label %" + pc_label(ins.otherwise));
        open_ = false;
        return;
    }
    const std::string taken = fresh_label();
    const std::string not_taken = fresh_label();
    line("br i1 " + value + ", label %" + taken + ", label %" + not_taken);
    start_block(taken);
    hit("mir.branch.true", ins.pos);
    line("br label %" + pc_label(ins.target));
    start_block(not_taken);
    hit("mir.branch.false", ins.pos);
    line("br label %" + pc_label(ins.otherwise));
    open_ = false;
}

bool FunctionEmitter::exports_repl_bindings() const {
    return ctx_.repl && index_ == 0 && !ctx_.module.repl_binding_outputs.empty();
}

void FunctionEmitter::export_repl_bindings() {
    // 첫 출력은 식의 결과 자리다. 이 슬롯들은 성공할 때에만 쓰며,
    // 공통 프레임 정리가 각 슬롯의 기존 값을 놓기 전에 실행한다.
    for (Index i = 0; i < ctx_.module.repl_binding_outputs.size(); ++i) {
        const auto slot = ctx_.module.repl_binding_outputs[i];
        const auto type = slot_type(slot);
        if (owns_type(type)) invalid("persistent native REPL bindings must be copyable");
        auto value = load(slot);
        if (is_counted(type)) retain(value, type);
        if (repl_widen_bit(type)) {
            auto encoded = temp();
            line(encoded + " = zext i1 " + value + " to i32");
            value = std::move(encoded);
        }
        const auto address = temp();
        line(address + " = getelementptr %salus.repl.value, ptr %bindings_out, i64 " +
             std::to_string(i + 1) + ", i32 " + std::to_string(repl_value_field(ctx_.module, type)));
        line("store " + repl_value_type(type) + ' ' + value + ", ptr " + address);
    }
}

void FunctionEmitter::ret(const Instruction& ins) {
    if (ins.args.size() != (fn_.result == Type::Unit ? 0u : 1u)) {
        invalid("return operand count does not match the function result");
    }
    std::string value;
    const std::string res_ty = ret_llvm_type(fn_);
    if (fn_.result != Type::Unit) {
        const Index src = arg(ins, 0);
        if (!types_match(slot_type(src), fn_.result)) invalid("return type mismatch");
        if (ctx_.unboxed.is_unboxed(fn_.result)) {
            if (is_unboxed_indirect_ret(fn_)) {
                const std::string sp = unboxed_ptr(src);
                emit_unboxed_copy(coroutine_ ? std::string("%retval") : std::string("%sret"), sp, fn_.result);
                if (ctx_.unboxed.type_needs_drop(fn_.result)) emit_clear_unboxed_at(sp, fn_.result);
            } else {
                value = fn_.result_borrowed ? unboxed_ptr(src) : load_unboxed_val(src);
                if (!fn_.result_borrowed && ctx_.unboxed.type_needs_drop(fn_.result)) {
                    emit_clear_unboxed_at(unboxed_ptr(src), fn_.result);
                }
                if (coroutine_ || has_counted_slots_) line("store " + res_ty + ' ' + value + ", ptr %retval");
            }
        } else {
            value = load(src);
            if (is_counted(fn_.result)) retain(value, fn_.result); // 프레임 정리 후 호출자에게 이전된다.
            if (owns_type(fn_.result) && !fn_.result_borrowed) clear(src); // 호출자에게 이동된다.
            if (coroutine_ || has_counted_slots_) line("store " + res_ty + ' ' + value + ", ptr %retval");
        }
    }
    if (exports_repl_bindings()) export_repl_bindings();
    hit("mir.return", ins.pos);
    if (has_counted_slots_) {
        exit_used_ = true;
        line("br label %exit");
    } else if (coroutine_) {
        line("ret i32 0");
    } else if (fn_.result == Type::Unit || is_unboxed_indirect_ret(fn_)) {
        line("ret void");
    } else {
        line("ret " + res_ty + ' ' + value);
    }
    open_ = false;
}

void FunctionEmitter::release_counted_slots() {
    for (Index s = 0; s < fn_.slots.size(); ++s) {
        if (is_counted(fn_.slots[s])) {
            const std::string handle = temp();
            line(handle + " = load ptr, ptr " + slot_name(s));
            release(handle, fn_.slots[s]);
        }
    }
    if (format_slot_) {
        const std::string builder = temp();
        line(builder + " = load ptr, ptr " + std::string(kFormatSlot));
        release(builder, Type::Text);
    }
}

void FunctionEmitter::emit_exit() {
    start_block("exit");
    release_counted_slots();
    if (coroutine_) {
        line("ret i32 0");
        open_ = false;
        return;
    }
    if (fn_.result == Type::Unit || is_unboxed_indirect_ret(fn_)) {
        line("ret void");
    } else {
        const std::string res_ty = ret_llvm_type(fn_);
        const std::string value = temp();
        line(value + " = load " + res_ty + ", ptr %retval");
        line("ret " + res_ty + ' ' + value);
    }
    open_ = false;
}

void FunctionEmitter::unwind_drop(Index slot) {
    const std::string value = temp();
    line(value + " = load ptr, ptr " + slot_name(slot));
    clear(slot);
    ctx_.runtime.owned_drop = true;
    if (ctx_.repl) line("call void @salus_repl_owned_drop(ptr " + value + ", i32 %depth, i32 1)");
    else line("call void @salus_owned_drop(ptr " + value + ", i32 %depth)");
}

void FunctionEmitter::emit_landing_pad() {
    start_block("lpad");
    line("%lp = landingpad { ptr, i32 } cleanup");
    if (coroutine_ && (has_child_calls_ || has_supervise_)) {
        const std::string cp = temp(), cf = temp();
        line(cp + " = load ptr, ptr %child_ptr");
        line(cf + " = load ptr, ptr %child_free_ptr");
        line("store ptr null, ptr %child_ptr");
        line("store ptr null, ptr %child_free_ptr");
        line("call void @salus_coro_free_with(ptr " + cp + ", ptr " + cf + ")");
    }
    auto drop_owner_at_unwind = [&](Index slot) {
        const Type t = fn_.slots[slot];
        if (!ctx_.unboxed.is_unboxed(t)) {
            unwind_drop(slot);
        } else if (ctx_.unboxed.type_needs_drop(t) && !is_unboxed_borrowed_slot(slot)) {
            emit_drop_unboxed_at(slot_name(slot), t, true);
        }
    };
    for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it) {
        if (*it != fn_.protected_result) {
            drop_owner_at_unwind(*it);
        }
    }
    if (fn_.protected_result != none) {
        drop_owner_at_unwind(fn_.protected_result);
    }
    release_counted_slots();
    line("resume { ptr, i32 } %lp");
    open_ = false;
}

void emit_trace(const Function& entry, bool result, RuntimeUse& runtime, std::ostream& out) {
    if (!result) {
        return;
    }
    if (entry.result == Type::Unit) {
        runtime.result_unit = true;
        out << "  call void @salus_result_unit()\n";
        return;
    }
    if (entry.result != Type::I32) {
        invalid("entry result must be unit or i32 to be traced");
    }
    runtime.result_i32 = true;
    out << "  call void @salus_result_i32(i32 %result)\n";
}

std::string emit_entry_call(const Context& ctx, std::ostream& out, std::uint32_t dbg_loc) {
    const auto& module = ctx.module;
    auto& runtime = ctx.runtime;
    const Function& entry = module.functions[module.entry];
    const auto result = entry.result;
    const std::string dbg = dbg_loc != 0 ? ", !dbg !" + std::to_string(dbg_loc) : "";
    const std::string res_ty = ctx.unboxed.val_type(result);
    if (result == Type::Unit) {
        out << "  call void " << function_symbol(module.entry) << "(i32 1)" << dbg << '\n';
        return "0";
    }
    const bool indirect =
        !entry.result_borrowed && ctx.unboxed.is_unboxed(result) && ctx.unboxed.size_of(result) > kIndirectUnboxedThreshold;
    bool boxed_unboxed = false;
    if (indirect) {
        out << "  %main.box = alloca " << res_ty << '\n'
            << "  call void " << function_symbol(module.entry) << "(i32 1, ptr %main.box)" << dbg << '\n';
        boxed_unboxed = true;
    } else {
        out << "  %result = call " << res_ty << ' ' << function_symbol(module.entry) << "(i32 1)" << dbg << '\n';
    }
    if (module.result_main) {
        if (ctx.unboxed.is_unboxed(result)) {
            if (!boxed_unboxed) {
                out << "  %main.box = alloca " << res_ty << "\n"
                       "  store " << res_ty << " %result, ptr %main.box\n";
                boxed_unboxed = true;
            }
            out << "  %main.status = load i32, ptr %main.box\n";
        } else {
            runtime.owned_cell = true;
            out << "  %main.tag = call ptr @salus_owned_cell(ptr %result, i32 0)\n"
                   "  %main.status = load i32, ptr %main.tag\n";
        }
    }
    if (ctx.unboxed.type_needs_drop(result)) {
        if (!boxed_unboxed) {
            out << "  %main.box = alloca " << res_ty << "\n"
                   "  store " << res_ty << " %result, ptr %main.box\n";
        }
        const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, result);
        out << "  call void " << dsym << "(ptr %main.box, i32 0)\n";
    } else if (module.owns(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.owned_drop = true;
        out << "  call void @salus_owned_drop(ptr %result, i32 0)\n";
    } else if (is_array(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.array_release = true;
        out << "  call void @salus_array_release(ptr %result)\n";
    } else if (ctx.dynamic_text && is_text_like(result)) {
        runtime.text_release = true;
        out << "  call void @salus_text_release(ptr %result)\n";
    }
    return module.result_main ? "%main.status" : result == Type::I32 ? "%result" : "0";
}

void emit_entry_report(const Context& ctx, bool trace, const std::string& status, std::ostream& out) {
    if (ctx.module.result_main) {
        ctx.runtime.result_checked = true;
        out << "  call void @salus_result_checked(i32 " << status << ", i32 " << trace << ")\n";
    } else {
        emit_trace(ctx.module.functions[ctx.module.entry], trace, ctx.runtime, out);
    }
}

// 기록 가능한 진입 래퍼가 받는 경로 상수 표다. 연결 순서(0번이 시작 소스)이고, 패닉 호출이 넘기는 경로와 같은
// 상수를 가리키므로 런타임이 실패한 파일을 포인터로 찾는다. 다중 파일 태스크 모듈이 쓰던 @salus.sources와 같다.
std::string emit_source_table(const Context& ctx, std::ostream& out) {
    const std::size_t count = std::max<std::size_t>(ctx.module.sources.size(), 1);
    out << "@salus.sources = private unnamed_addr constant [" << count << " x ptr] [";
    for (std::size_t i = 0; i < count; ++i)
        out << (i ? ", " : "") << "ptr " << ctx.pool.c_string(ctx.source_of({1, 1, static_cast<std::uint32_t>(i)}));
    out << "]\n\n";
    return "ptr @salus.sources, i32 " + std::to_string(count);
}

std::string template_args(const Context& ctx, const std::string& recording) {
    return "ptr " + ctx.pool.bytes(recording) + ", i64 " + std::to_string(recording.size());
}

int schedule_order(const RunOptions& options) { return options.child_first ? 1 : options.newest_first ? 2 : 0; }

// 기록 틀을 넣은 태스크 없는 모듈의 진입점이다. 썽크는 진입 함수의 i32, Result 상태 또는 void의 0을 돌려주고,
// 런타임 래퍼가 인수(--record ...)를 읽은 뒤 되감기 모듈의 패닉을 잡는다. 기록 옵션이 없으면 인수를 읽지 않는다.
void emit_recordable_main(const Context& ctx, bool result, const RunOptions& options, const std::string& recording,
                          std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    std::uint32_t entry_loc = 0;
    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes;
    if (ctx.dwarf) {
        const auto& entry_fn = module.functions[module.entry];
        const auto sp = ctx.dwarf->subprogram("salus.entry", "salus.entry", ctx.source_of(entry_fn.pos), entry_fn.pos.line);
        entry_loc = ctx.dwarf->location(sp, ctx.source_of(entry_fn.pos), entry_fn.pos.line, entry_fn.pos.column);
        out << " !dbg !" << sp;
    }
    out << " {\nentry:\n";
    const auto status = emit_entry_call(ctx, out, entry_loc);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << status << "\n}\n\n";
    const std::string table = emit_source_table(ctx, out);
    (module.result_main ? runtime.native_main_result : runtime.native_main) = true;
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    }
    out << "  %status = call i32 @salus_native_main" << (module.result_main ? "_result" : "")
        << "(i32 %argc, ptr %argv, ptr " << kEntryThunk << ", " << table
        << ", i32 " << schedule_order(options) << ", " << template_args(ctx, recording) << ")\n";
    out << "  ret i32 %status\n}\n";
}

// Release entry wrapper for non-task modules: rejects recording options and reports panics without linking record/replay machinery.
void emit_release_main(const Context& ctx, bool result, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << " {\nentry:\n";
    const auto status = emit_entry_call(ctx, out, 0);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << status << "\n}\n\n";
    (module.result_main ? runtime.native_main_result_release : runtime.native_main_release) = true;
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    }
    if (ctx.release && ctx.anti_attach) {
        runtime.release_harden_anti_attach = true;
        out << "  call void @salus_release_harden_anti_attach()\n";
    }
    out << "  %status = call i32 @salus_native_main" << (module.result_main ? "_result" : "")
        << "_release(i32 %argc, ptr %argv, ptr " << kEntryThunk << ")\n";
    out << "  ret i32 %status\n}\n";
}

// emit-llvm --no-salus-runtime의 진입점이다. Salus 런타임을 부르지 않는 모듈만 받는다. 기록 옵션은 실행 파일이
// 기록할 수 없으므로 C 런타임의 strcmp·write만으로 찾아 종료 코드 2로 거부한다. 그 밖의 인수는 읽지 않는다.
void emit_self_contained_main(const Context& ctx, std::ostream& out) {
    const Module& module = ctx.module;
    const Function& entry = module.functions[module.entry];
    const std::string record = ctx.pool.c_string("--record"), embed = ctx.pool.c_string("--embed-input");
    const std::string message = "salus: this executable was emitted with --no-salus-runtime and cannot record; "
                                "build it with salus build, or link emit-llvm output without that option to libsalus_rt.a\n";
    const std::string text = ctx.pool.bytes(message);
    out << "declare i32 @strcmp(ptr, ptr)\ndeclare i64 @write(i32, ptr, i64)\n\n";
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n  br label %scan\n";
    out << "scan:\n  %i = phi i32 [ 1, %entry ], [ %next, %other ]\n  %more = icmp slt i32 %i, %argc\n"
        << "  br i1 %more, label %check, label %run\n";
    out << "check:\n  %slot = getelementptr inbounds ptr, ptr %argv, i32 %i\n  %arg = load ptr, ptr %slot\n"
        << "  %r = call i32 @strcmp(ptr %arg, ptr " << record << ")\n  %is_record = icmp eq i32 %r, 0\n"
        << "  %e = call i32 @strcmp(ptr %arg, ptr " << embed << ")\n  %is_embed = icmp eq i32 %e, 0\n"
        << "  %refused = or i1 %is_record, %is_embed\n  br i1 %refused, label %refuse, label %other\n";
    out << "other:\n  %next = add nsw i32 %i, 1\n  br label %scan\n";
    out << "refuse:\n  %written = call i64 @write(i32 2, ptr " << text << ", i64 " << message.size() << ")\n"
        << "  ret i32 2\n";
    out << "run:\n  call " << llvm_type(entry.result) << ' ' << function_symbol(module.entry) << "(i32 1)\n"
        << "  ret i32 0\n}\n";
}

void emit_main(const Context& ctx, bool result, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    // 예외 기반 모듈(구조체나 동적 텍스트)은 프레임이 풀리고 해제된 뒤
    // salus_try_main에서 Salus 패닉을 잡는다.
    const bool guarded = ctx.owning;
    std::uint32_t entry_loc = 0;
    std::string sp_suffix;
    if (ctx.dwarf) {
        const auto& entry_fn = module.functions[module.entry];
        const auto sp = ctx.dwarf->subprogram(
            guarded ? "salus.entry" : "main", guarded ? "salus.entry" : "main",
            ctx.source_of(entry_fn.pos), entry_fn.pos.line);
        entry_loc = ctx.dwarf->location(sp, ctx.source_of(entry_fn.pos), entry_fn.pos.line, entry_fn.pos.column);
        sp_suffix = " !dbg !" + std::to_string(sp);
    }
    if (guarded) out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << sp_suffix << " {\nentry:\n";
    else if (module.live_io) {
        runtime.live_set_args = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << sp_suffix << " {\nentry:\n"
            << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    } else {
        out << "define i32 @main()" << ctx.attributes << sp_suffix << " {\nentry:\n";
    }
    const auto status = emit_entry_call(ctx, out, entry_loc);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << (module.result_main ? status : "0") << "\n}\n\n";
    if (!guarded) return;
    runtime.try_main = true;
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n"
            << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    } else {
        out << "define i32 @main()" << ctx.attributes << " {\nentry:\n";
    }
    out << "  %status = call i32 @salus_try_main(ptr " << kEntryThunk << ")\n";
    out << "  ret i32 %status\n}\n";
}

// spawn 대상 하나의 태스크 진입점: 런타임 소유 상자의 타입이 지정된 인자 셀을 풀고,
// 낮춘 대상을 새 루트 프레임으로 실행한다. 피호출자 프롤로그는
// 자신의 복사 배열 매개변수를 retain하며, 상자는 자신의 것을 유지한다.

} // namespace salus::mir::llvm_codegen

namespace salus::mir {

using namespace llvm_detail;
using namespace llvm_codegen;

void emit_llvm(const Module& module, const std::string& source, std::ostream& ir, bool hits,
               const RunOptions& options, bool sanitize_native, const NativeRecording* recording,
               const std::string& target_triple, bool release, bool anti_attach) {
    validate_target_triple(target_triple);
    verify_entry_or_throw(module);

    std::vector<bool> emit_fn(module.functions.size(), true);
    if (release) {
        emit_fn.assign(module.functions.size(), false);
        std::vector<bool> is_dtor_fn(module.functions.size(), false);
        for (const StructShape& shape : module.structures) {
            if (shape.destructor != none && shape.destructor < module.functions.size()) {
                is_dtor_fn[shape.destructor] = true;
            }
        }
        std::vector<Index> work;
        auto mark_fn = [&](Index idx) {
            if (idx < module.functions.size() && !module.functions[idx].is_test_only && !emit_fn[idx]) {
                emit_fn[idx] = true;
                work.push_back(idx);
            }
        };
        std::vector<bool> visited_shape(module.structures.size(), false);
        std::vector<bool> visited_array(module.arrays.size(), false);
        auto mark_shape = [&](auto& self_shape, auto& self_array, Index sid) -> void {
            if (sid >= module.structures.size() || visited_shape[sid]) return;
            visited_shape[sid] = true;
            const StructShape& sh = module.structures[sid];
            if (sh.destructor != none) mark_fn(sh.destructor);
            auto walk_ty = [&](const Type& ty) {
                if (ty.kind == Type::Struct && ty.shape != none) self_shape(self_shape, self_array, ty.shape);
                else if (ty.kind == Type::Array && ty.shape != none) self_array(self_array, self_shape, ty.shape);
            };
            for (const Type& fty : sh.fields) walk_ty(fty);
            if (sh.vector_element) walk_ty(*sh.vector_element);
            if (sh.sync_payload) walk_ty(*sh.sync_payload);
            for (const auto& v : sh.variants) {
                for (const Type& vty : v) walk_ty(vty);
            }
        };
        auto mark_array = [&](auto& self_array, auto& self_shape, Index aid) -> void {
            if (aid >= module.arrays.size() || visited_array[aid]) return;
            visited_array[aid] = true;
            const Type& elem = module.arrays[aid].element;
            if (elem.kind == Type::Struct && elem.shape != none) self_shape(self_shape, self_array, elem.shape);
            else if (elem.kind == Type::Array && elem.shape != none) self_array(self_array, self_shape, elem.shape);
        };
        auto walk_type = [&](const Type& ty) {
            if (ty.kind == Type::Struct && ty.shape != none) mark_shape(mark_shape, mark_array, ty.shape);
            else if (ty.kind == Type::Array && ty.shape != none) mark_array(mark_array, mark_shape, ty.shape);
        };
        mark_fn(module.entry);
        for (Index i = 0; i < module.functions.size(); ++i) {
            const Function& fn = module.functions[i];
            if (!fn.is_test_only && !fn.block_local && !fn.method_specialization && !is_dtor_fn[i]) {
                mark_fn(i);
            }
        }
        for (std::size_t q = 0; q < work.size(); ++q) {
            const Function& fn = module.functions[work[q]];
            walk_type(fn.result);
            for (const Type& sty : fn.slots) walk_type(sty);
            for (const Instruction& ins : fn.code) {
                if (ins.op == Op::Call || ins.op == Op::FnRef || ins.op == Op::Spawn || ins.op == Op::SpawnJob ||
                    ins.op == Op::Supervise) {
                    mark_fn(ins.target);
                    if (ins.op == Op::Supervise) mark_fn(ins.secondary_target);
                }
                if (ins.op == Op::MakeStruct && ins.target != none) {
                    mark_shape(mark_shape, mark_array, ins.target);
                }
            }
        }
    }

    ConstantPool pool;
    RuntimeUse runtime;
    runtime.located = !module.sources.empty();
    bool dynamic_text = false;
    bool explicit_nonfinite = false;
    std::set<Index> spawn_targets;
    std::set<Index> notify_targets;
    std::vector<Index> job_targets;
    for (Index index = 0; index < module.functions.size(); ++index) {
        if (!emit_fn[index]) continue;
        const Function& function = module.functions[index];
        for (const Instruction& ins : function.code) {
            if (ins.op == Op::ExplicitNonfinite) explicit_nonfinite = true;
            if (ins.op == Op::Spawn || ins.op == Op::SpawnJob || ins.op == Op::Supervise) spawn_targets.insert(ins.target);
            if (ins.op == Op::Supervise) notify_targets.insert(ins.secondary_target);
            if (ins.op == Op::SpawnJob) job_targets.push_back(ins.target);
            // 소유된 동적 텍스트를 생성하는 모든 생산자는 계수 텍스트 슬롯을 활성화한다.
            if (ins.op == Op::Format || ins.op == Op::ReadLine || ins.op == Op::TextField ||
                ins.op == Op::TextTrim || ins.op == Op::TextReplace || ins.op == Op::TextSlice ||
                ins.op == Op::PatientIdNew ||
                (ins.op == Op::ExternCall && ins.dst != none && function.slots.at(ins.dst) == Type::Text) ||
                (ins.op == Op::LiveIo && ins.dst != none && function.slots.at(ins.dst) == Type::Text))
                dynamic_text = true;
        }
    }
    const UnboxedInfo unboxed = compute_unboxed_info(module, false, dynamic_text, hits);
    const bool owning = module.live_io || unboxed.has_boxed_struct || unboxed.has_unboxed_drop ||
                        module.tasks || dynamic_text;
    const std::set<Index> job_target_set(job_targets.begin(), job_targets.end());
    const auto ahead = ahead_kernels(module, std::move(job_targets));
    std::vector<bool> suspendable;
    std::vector<bool> needs_sync;
    analyze_coroutines(module, false, suspendable, needs_sync);
    const bool self_contained = recording && recording->self_contained;
    // 무런타임 실행 파일은 외부에서 f64 값을 받고 들어오는 경로가 없다. 명시
    // 비유한 값도 없으면 항등 변환은 실패하지 않으므로 종전처럼 진단 호출을 생성하지 않는다.
    std::optional<DwarfBuilder> dwarf;
    if (!release) dwarf.emplace(source);
    const bool use_c_abi_ext = target_uses_c_abi_ext(target_triple);
    const UnboxedDropUse unboxed_uses;
    const Context context{module, source, hits, owning, dynamic_text, pool, runtime, ahead, suspendable, unboxed,
                          unboxed_uses, sanitize_native ? " sanitize_address" : "", false,
                          self_contained && !explicit_nonfinite, release, release && anti_attach,
                          dwarf ? &*dwarf : nullptr, use_c_abi_ext};

    std::ostringstream frame_types;
    std::ostringstream body;
    for (Index index = 0; index < module.functions.size(); ++index) {
        if (!emit_fn[index]) continue;
        if (!module.tasks || needs_sync[index]) {
            FunctionEmitter(context, index, body).emit();
        }
        if (module.tasks && suspendable[index]) {
            FunctionEmitter(context, index, body, &frame_types).emit_coroutine();
        }
    }
    bool has_destructor = false;
    for (const StructShape& shape : module.structures) {
        if (shape.destructor == none || !emit_fn[shape.destructor]) continue;
        emit_destructor_callback(context, shape.destructor, body);
        has_destructor = true;
    }
    const Type entry_result = module.functions[module.entry].result;
    if (unboxed.type_needs_drop(entry_result)) {
        (void)unboxed_uses.record_drop(unboxed, entry_result);
    }
    emit_unboxed_drop_helpers(context, body);
    if (hits && has_destructor) emit_drop_hit(context, body);
    for (Index target : job_target_set) {
        emit_task_callback(context, target, body);
    }
    if (module.tasks) {
        for (Index target : spawn_targets) {
            emit_coro_task_callback(context, target, body);
        }
    }
    for (Index target : notify_targets) {
        emit_supervise_notify_callback(context, target, body);
    }
    if (self_contained) {
        // 아무것도 쓰기 전에 거부하므로 표준 출력에는 일부 IR도 남지 않는다.
        if (module.tasks || options.result_trace || runtime.needs_runtime())
            throw NoSalusRuntime("--no-salus-runtime: this program calls the Salus runtime; link the ordinary "
                                 "emit-llvm output with libsalus_rt.a or use salus build");
        emit_self_contained_main(context, body);
    } else if (module.tasks) {
        RunOptions effective_options = options;
        if (release) {
            effective_options.result_trace = nullptr;
            effective_options.task_trace = nullptr;
        }
        emit_tasks_main(context, effective_options,
                        (!release && recording && !module.live_io) ? &recording->template_bytes : nullptr, body);
    } else if (release) {
        emit_release_main(context, false, body);
    } else if (recording) {
        emit_recordable_main(context, options.result_trace != nullptr, options,
                             module.live_io ? std::string{} : recording->template_bytes, body);
    } else {
        emit_main(context, options.result_trace != nullptr, body);
    }

    ir << "; Salus MIR module\n";
    if (!target_triple.empty()) ir << "target triple = \"" << target_triple << "\"\n";
    ir << "\n";
    pool.emit(ir);
    runtime.emit(ir);
    for (const auto& ext : module.externs) {
        if (ext.name == "salus_rt_audit_write_checkpoint_secret" ||
            ext.name == "salus_rt_audit_verify_with_checkpoint_secret") {
            continue;
        }
        if (runtime.audit_checkpoint_c &&
            (ext.name == "salus_rt_audit_write_checkpoint" ||
             ext.name == "salus_rt_audit_verify_with_checkpoint")) {
            continue;
        }
        ir << "declare "
           << (ext.result == Type::Unit ? std::string("void")
               : ext.result == Type::Text ? std::string("ptr")
               : (c_abi_ret_prefix(ext.result, use_c_abi_ext) + llvm_type(ext.result)))
           << " @" << ext.name << '(';
        for (std::size_t i = 0; i < ext.params.size(); ++i) {
            if (i > 0) ir << ", ";
            const bool borrowed = i < ext.param_borrowed.size() && ext.param_borrowed[i];
            ir << ((ext.params[i] == Type::Text || borrowed)
                       ? std::string("ptr")
                       : (llvm_type(ext.params[i]) + c_abi_param_suffix(ext.params[i], use_c_abi_ext)));
        }
        ir << ")\n";
    }
    if (!module.externs.empty()) ir << '\n';
    if (!frame_types.view().empty()) ir << frame_types.view() << '\n';
    ir << body.view();
    if (std::ranges::any_of(module.functions, [](const Function& f) { return f.class_c_no_alloc; })) {
        ir << "attributes #0 = { \"warn-stack-size\"=\"8192\" }\n";
    }
    if (dwarf) dwarf->emit(ir);
}

static void emit_repl_runtime_bridges(std::ostream& ir, std::string_view sanitize) {
    struct Bridge {
        std::string_view symbol, result, parameters;
        bool host_context = false;
    };
    // NativeReplLibrary가 타입을 붙여 set_runtime을 부르는 순서와 같다.
    constexpr Bridge bridges[] = {
        {"salus_repl_text_literal", "ptr", "ptr %bytes, i64 %size"},
        {"salus_text_retain", "void", "ptr %text"},
        {"salus_text_release", "void", "ptr %text"},
        {"salus_format_new", "ptr", ""},
        {"salus_format_append", "void", "ptr %out, i32 %kind, ptr %slot, ptr %label, i64 %size"},
        {"salus_text_equal", "i32", "ptr %a, i64 %an, ptr %b, i64 %bn"},
        {"salus_read_line", "ptr", "", true},
        {"salus_text_field", "ptr", "ptr %value, ptr %separator, i32 %index"},
        {"salus_text_field_count", "i32", "ptr %value, ptr %separator"},
        {"salus_text_byte_len", "i32", "ptr %value"},
        {"salus_text_contains_only", "i32", "ptr %value, ptr %alphabet"},
        {"salus_text_parse_int_ok", "i32", "ptr %value, i32 %kind"},
        {"salus_text_valid_code", "i32", "ptr %value, i32 %system"},
        {"salus_text_parse_int_value", "i64", "ptr %value, i32 %kind"},
        {"salus_hypot3", "double", "double %x, double %y, double %z"},
        {"salus_array_new", "ptr", "i32 %count, i32 %element"},
        {"salus_array_at", "ptr", "ptr %array, i32 %index"},
        {"salus_array_retain", "void", "ptr %array"},
        {"salus_array_release", "void", "ptr %array"},
        {"salus_array_for_write", "ptr", "ptr %array, i32 %length, i32 %reuse"},
        {"salus_array_slice_data", "ptr", "ptr %array, i32 %offset, i32 %length"},
        {"salus_array_slice_stride", "i32", "ptr %array"},
        {"salus_repl_owned_new", "ptr", "i32 %count, i32 %file, ptr %name, i32 %line, i32 %column"},
        {"salus_owned_cell", "ptr", "ptr %object, i32 %field"},
        {"salus_owned_tag", "void", "ptr %object, i32 %field, i32 %kind"},
        {"salus_object_slice_data", "ptr", "ptr %object, i32 %offset, i32 %length"},
        {"salus_object_slice_stride", "i32", ""},
        {"salus_repl_owned_drop", "void", "ptr %object, i32 %depth, i32 %unwind", true},
        {"salus_check_call", "void", "i32 %depth, ptr %name, ptr %source, i32 %line, i32 %col", true},
        {"salus_vector_len", "i32", "ptr %object"},
        {"salus_vector_append", "ptr", "ptr %object, i32 %kind"},
        {"salus_vector_erase", "void", "ptr %object, i32 %index"},
        {"salus_vector_swap_erase", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_keep", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_reject", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_finish", "void", "ptr %object"},
        {"salus_arc_wrap", "ptr", "ptr %box"},
        {"salus_arc_clone", "ptr", "ptr %source"},
        {"salus_arc_borrow", "ptr", "ptr %source"},
        {"salus_audit_validate_phi_reason", "ptr", "ptr %data, i64 %size"},
        {"salus_secret_from_text", "ptr", "ptr %text, i32 %wipe"},
        {"salus_secret_from_bytes", "ptr", "ptr %bytes"},
        {"salus_secret_from_u8_array", "ptr", "ptr %arr, i32 %len"},
        {"salus_secret_from_raw", "ptr", "ptr %buf, i64 %len"},
        {"salus_secret_ct_eq", "i32", "ptr %a, ptr %b"},
        {"salus_secret_byte_len", "i32", "ptr %s"},
        {"salus_secret_try_mlock", "i32", "ptr %s"},
        {"salus_patient_id_normalize", "ptr", "ptr %raw"},
        {"salus_patient_id_ct_eq", "i32", "ptr %a, ptr %b"},
        {"salus_patient_id_is_empty", "i32", "ptr %a"},
    };
    for (const auto& bridge : bridges) ir << '@' << bridge.symbol << ".host = internal global ptr null\n";
    ir << "\ndefine void @salus_repl_set_runtime(";
    for (std::size_t i = 0; i < std::size(bridges); ++i) ir << (i ? ", " : "") << "ptr %p" << i;
    ir << ')' << sanitize << " {\n";
    for (std::size_t i = 0; i < std::size(bridges); ++i)
        ir << "  store ptr %p" << i << ", ptr @" << bridges[i].symbol << ".host\n";
    ir << "  ret void\n}\n\n";
    for (const auto& bridge : bridges) {
        ir << "define internal " << bridge.result << " @" << bridge.symbol << '(' << bridge.parameters << ')'
           << sanitize << " uwtable {\n"
              "  %callback = load ptr, ptr @" << bridge.symbol << ".host\n";
        if (bridge.host_context) ir << "  %context = load ptr, ptr @salus_repl_context\n";
        ir << (bridge.result == "void" ? "  call " : "  %result = call ") << bridge.result << " %callback(";
        if (bridge.host_context) ir << "ptr %context" << (bridge.parameters.empty() ? "" : ", ");
        ir << bridge.parameters << ")\n"
           << "  ret " << bridge.result << (bridge.result == "void" ? "" : " %result") << "\n}\n\n";
    }
}

void emit_repl_llvm(const Module& module, std::ostream& ir, bool sanitize_native, bool cell) {
    if (module.live_io) throw std::runtime_error("binary I/O is unavailable in the REPL");
    if (module.tasks) throw std::runtime_error("native REPL requires synchronous modules");
    verify_repl_entry_or_throw(module, cell);
    ConstantPool pool;
    RuntimeUse runtime;
    const std::vector<bool> ahead(module.functions.size());
    const std::vector<bool> suspendable(module.functions.size());
    const std::string_view entry = cell ? "cell" :
        module.sources.empty() ? "module" : std::string_view(module.sources.front());
    // 문자열 리터럴만 있는 판에서도 네이티브 문자열의 소유권과 언와인드 경로를 사용한다.
    const std::string_view sanitize = sanitize_native ? " sanitize_address" : "";
    const UnboxedInfo unboxed = compute_unboxed_info(module, true, true, false);
    const UnboxedDropUse unboxed_uses;
    const Context context{module, entry, false, true, true, pool, runtime, ahead, suspendable, unboxed,
                          unboxed_uses, sanitize_native ? " sanitize_address uwtable" : " uwtable", true, false, false,
                          false, nullptr, target_uses_c_abi_ext("")};
    std::ostringstream body;
    const auto value_type = [&](Type type) {
        while (is_array(type)) type = shape_of(module, type).element;
        return type == Type::I32 || type == Type::Bool || is_text_like(type) || type == Type::F64 ||
               is_point(type) || is_affine(type) || type.kind == Type::Struct;
    };
    const auto local_slot_type = [&](Type type) {
        if (type.kind == Type::Slice) {
            if (type.shape >= module.slices.size()) return false;
            type = module.slices[type.shape].element;
        }
        while (is_array(type)) type = shape_of(module, type).element;
        return value_type(type) || type == Type::Unit || type == Type::Range || type == Type::F32;
    };
    for (Index index = 0; index < module.functions.size(); ++index) {
        const auto& fn = module.functions[index];
        if (cell && index > 0 && fn.code.empty()) continue;
        if (fn.parameters > fn.slots.size()) invalid("function has more parameters than slots");
        if ((fn.result != Type::Unit && !value_type(fn.result)) ||
            !std::all_of(fn.slots.begin(), fn.slots.begin() + fn.parameters, value_type))
            throw std::runtime_error("unsupported native REPL parameter or result type");
        if (!std::all_of(fn.slots.begin(), fn.slots.end(), local_slot_type))
            throw std::runtime_error("unsupported native REPL function value type");
        for (const auto& ins : fn.code) {
            if (ins.op != Op::Print) continue;
            const auto type = fn.slots.at(ins.args.at(0));
            if (!value_type(type) || is_array(type) || module.owns(type) || type == Type::Phi || type == Type::PatientId)
                throw std::runtime_error("native REPL output requires an unprotected displayable value");
        }
        FunctionEmitter(context, index, body).emit();
        if (fn.name.starts_with('~')) {
            emit_destructor_callback(context, index, body);
            continue;
        }
        if (cell && index > 0) continue;
        body << "define void @salus_repl_call_" << index << "(i32 %depth, ptr %args, ptr %out)" << sanitize
             << " uwtable {\nentry:\n";
        std::string arguments = "i32 %depth";
        if (cell && !module.repl_binding_outputs.empty()) arguments += ", ptr %out";
        for (Index p = 0; p < fn.parameters; ++p) {
            const Type type = fn.slots[p];
            const bool owned = module.owns(type);
            body << "  %addr" << p << " = getelementptr %salus.repl.value, ptr %args, i64 " << p << ", i32 "
                 << (owned ? repl_owner_field : repl_value_field(module, type)) << '\n'
                 << "  %arg" << p << " = load " << repl_value_type(type) << ", ptr %addr" << p << '\n';
            if (owned) {
                // 객체 인수는 슬롯의 주소로 받는다. 래퍼 진입에서 소유 매개변수만 그 슬롯을 비운다.
                body << "  %object" << p << " = load ptr, ptr %arg" << p << '\n';
                if (std::find(fn.owners.begin(), fn.owners.end(), p) != fn.owners.end())
                    body << "  store ptr null, ptr %arg" << p << '\n';
                arguments += ", ptr %object" + std::to_string(p);
            } else if (repl_widen_bit(type)) {
                body << "  %bit" << p << " = trunc i32 %arg" << p << " to i1\n";
                arguments += ", i1 %bit" + std::to_string(p);
            } else arguments += ", " + llvm_type(type) + " %arg" + std::to_string(p);
        }
        body << (fn.result == Type::Unit ? "  call " : "  %result = call ") << llvm_type(fn.result) << ' '
             << function_symbol(index) << '(' << arguments << ")\n";
        if (fn.result != Type::Unit) {
            body << "  %field = getelementptr %salus.repl.value, ptr %out, i64 0, i32 "
                 << repl_value_field(module, fn.result) << '\n';
            if (repl_widen_bit(fn.result))
                body << "  %encoded = zext i1 %result to i32\n  store i32 %encoded, ptr %field\n";
            else body << "  store " << llvm_type(fn.result) << " %result, ptr %field\n";
        }
        body << "  ret void\n}\n\n";
    }
    const bool needs_panic = std::exchange(runtime.fail, false);
    const bool write_i32 = std::exchange(runtime.write_i32, false);
    const bool write_i32_quantity = std::exchange(runtime.write_i32_quantity, false);
    const bool write_f64 = std::exchange(runtime.write_f64, false);
    const bool write_quantity = std::exchange(runtime.write_quantity, false);
    const bool write_bool = std::exchange(runtime.write_bool, false);
    const bool write_text = std::exchange(runtime.write_text, false);
    const bool write_point = std::exchange(runtime.write_point, false);
    const bool audit = std::exchange(runtime.audit, false);
    runtime.audit_validate = false;
    runtime.hypot3 = false;
    runtime.text_retain = runtime.text_release = runtime.format_new = runtime.format_append = false;
    runtime.text_equal = runtime.read_line = false;
    runtime.text_field = runtime.text_field_count = runtime.text_byte_len = runtime.text_contains_only = false;
    runtime.text_parse_int_ok = runtime.text_parse_int_value = runtime.text_valid_code = false;
    runtime.array_new = runtime.array_at = runtime.array_retain = runtime.array_release = runtime.array_for_write =
        runtime.array_slice = false;
    runtime.owned_new = runtime.owned_cell = runtime.owned_tag = runtime.owned_drop = runtime.object_slice =
        runtime.check_call = false;
    runtime.arc = false;
    runtime.vector_len = runtime.vector_append = runtime.vector_erase = runtime.vector_swap_erase =
        runtime.vector_retain = false;
    runtime.secret_ops = false;
    runtime.patient_id_ops = false;
    if (runtime.needs_runtime())
        throw std::runtime_error("native REPL module requires unsupported runtime operations");

    ir << "%salus.repl.value = type { i32, ptr, double, " << kPointType << ", ptr, ptr, ptr }\n\n";
#if defined(__APPLE__)
    // ASan 전역 메타데이터와 보호 영역은 유지하되, 모아 둔 바이트는 데이터 세그먼트에 둔다.
    // Darwin이 자동으로 만드는 __TEXT,__asan_cstring 배치는 dylib 리로드에 실패할 수 있다.
    pool.emit(ir, sanitize_native ? ", section \"__DATA_CONST,__salus_const\"" : "");
    // 상수만 있는 셀은 최적화 뒤 전역 값이 없을 수 있다. 실제 디스패치 문맥을 유지해
    // ASan 패스가 공유 이미지의 등록 플래그를 생성하게 한다.
    if (sanitize_native)
        ir << "@llvm.compiler.used = appending global [1 x ptr] [ptr @salus_repl_context], section \"llvm.metadata\"\n";
#else
    pool.emit(ir);
#endif
    runtime.emit(ir);
    ir << "@salus_repl_panic = internal global ptr null\n\n"
          "@salus_repl_dispatch = internal global ptr null\n"
          "@salus_repl_context = internal global ptr null\n\n"
          "@salus_repl_output = internal global ptr null\n\n"
          "define void @salus_repl_set_dispatch(ptr %context, ptr %handler)" << sanitize << " {\n"
          "  store ptr %context, ptr @salus_repl_context\n"
          "  store ptr %handler, ptr @salus_repl_dispatch\n  ret void\n}\n\n"
          "define void @salus_repl_set_output(ptr %handler)" << sanitize << " {\n"
          "  store ptr %handler, ptr @salus_repl_output\n  ret void\n}\n\n"
          "define void @salus_repl_set_panic(ptr %handler)" << sanitize << " {\n"
          "  store ptr %handler, ptr @salus_repl_panic\n  ret void\n}\n\n";
    if (needs_panic)
        ir << "define internal void @salus_fail(ptr %source, i32 %line, i32 %col, ptr %message)"
           << sanitize << " cold noreturn uwtable {\n"
              "  %handler = load ptr, ptr @salus_repl_panic\n"
              "  %context = load ptr, ptr @salus_repl_context\n"
              "  call void %handler(ptr %context, ptr %source, i32 %line, i32 %col, ptr %message)\n  unreachable\n}\n\n";
    const auto writer = [&](std::string_view signature, NativeReplOutput type, std::string_view args) {
        ir << "define internal void @salus_write_" << signature << sanitize << " uwtable {\n"
              "  %handler = load ptr, ptr @salus_repl_output\n"
              "  %context = load ptr, ptr @salus_repl_context\n"
              "  call void %handler(ptr %context, i32 " << static_cast<std::int32_t>(type) << ", " << args << ")\n"
              "  ret void\n}\n\n";
    };
    if (write_i32) writer("i32(i32 %value)", NativeReplOutput::I32, "i32 %value, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    if (write_i32_quantity)
        writer("i32_quantity(i32 %value, ptr %unit, i64 %size)", NativeReplOutput::I32,
               "i32 %value, ptr %unit, i64 %size, double 0.0, double 0.0, double 0.0");
    if (write_f64) writer("f64(double %value)", NativeReplOutput::F64, "i32 0, ptr null, i64 0, double %value, double 0.0, double 0.0");
    if (write_quantity)
        writer("quantity(double %value, ptr %unit, i64 %size)", NativeReplOutput::F64,
               "i32 0, ptr %unit, i64 %size, double %value, double 0.0, double 0.0");
    if (write_bool) writer("bool(i32 %value)", NativeReplOutput::Bool, "i32 %value, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    if (write_text) writer("text(ptr %data, i64 %size)", NativeReplOutput::Text, "i32 0, ptr %data, i64 %size, double 0.0, double 0.0, double 0.0");
    if (write_point)
        writer("point(double %x, double %y, double %z, ptr %label, i64 %size)", NativeReplOutput::Point,
               "i32 0, ptr %label, i64 %size, double %x, double %y, double %z");
    if (audit)
        writer("audit()", NativeReplOutput::Audit, "i32 0, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    emit_repl_runtime_bridges(ir, sanitize);
    ir << body.str();
}

} // namespace salus::mir
