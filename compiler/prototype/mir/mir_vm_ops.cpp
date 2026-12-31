#include "mir_vm_internal.hpp"

namespace salus::mir::vm_detail {

void Machine::step() {
    Frame& frame = frames_.back();
    const auto& code = frame.function->code;
    if (frame.pc >= code.size()) {
        throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
    }
    const Instruction& inst = code[frame.pc];
    if (debugger_) frame.debug_pc = frame.pc;
    Index next = frame.pc + 1;

    switch (inst.op) {
    case Op::Integer:
        store(frame, inst.dst, integer_slot(frame.function->slots.at(inst.dst), inst.integer));
        break;
    case Op::Float:
        if (frame.function->slots.at(inst.dst) == Type::F32) {
            if (!std::isfinite(inst.number32))
                fail("overflow", inst.pos, "numeric overflow: the numeric literal is not a finite f32");
            store(frame, inst.dst, inst.number32);
            break;
        }
        if (!std::isfinite(inst.number)) {
            fail("overflow", inst.pos, "numeric overflow: the numeric literal is not a finite f64");
        }
        store(frame, inst.dst, inst.number);
        break;
    case Op::ExplicitNonfinite:
        if (frame.function->slots.at(inst.dst) == Type::F32) store(frame, inst.dst, inst.number32);
        else store(frame, inst.dst, inst.number);
        break;
    case Op::FloatMin:
    case Op::FloatMax:
        store(frame, inst.dst, float_bound(as<double>(arg(frame, inst, 0)), as<double>(arg(frame, inst, 1)),
                                           inst.op == Op::FloatMin));
        break;
    case Op::FloatIsNan:
        store(frame, inst.dst, std::isnan(as<double>(arg(frame, inst, 0))));
        break;
    case Op::FloatIsFinite:
        store(frame, inst.dst, std::isfinite(as<double>(arg(frame, inst, 0))));
        break;
    case Op::Boolean:
        store(frame, inst.dst, inst.integer != 0);
        break;
    case Op::String:
        store(frame, inst.dst, inst.text);
        break;
    case Op::Copy:
    case Op::Bind:
        if (inst.op == Op::Bind) hit("mir.bind", inst.pos);
        store(frame, inst.dst, operand(frame, inst, 0));
        break;
    case Op::Unary:
        store(frame, inst.dst, unary(inst, arg(frame, inst, 0)));
        break;
    case Op::Binary:
        store(frame, inst.dst,
              binary(inst, frame.function->slots.at(inst.args.at(0)), arg(frame, inst, 0), arg(frame, inst, 1)));
        break;
    case Op::ToFloat: {
        const auto& operand = arg(frame, inst, 0);
        if (frame.function->slots.at(inst.dst) == Type::F32)
            store(frame, inst.dst, static_cast<float>(integer_value(operand)));
        else {
            const auto* binary32 = std::get_if<float>(&operand);
            store(frame, inst.dst, binary32 ? static_cast<double>(*binary32) : static_cast<double>(integer_value(operand)));
        }
        break;
    }
    case Op::WidenSigned:
    case Op::WidenUnsigned:
        store(frame, inst.dst, integer_slot(frame.function->slots.at(inst.dst), integer_value(arg(frame, inst, 0))));
        break;
    case Op::NarrowI32U8: {
        const auto value = as<std::int32_t>(arg(frame, inst, 0));
        if (value < 0 || value > std::numeric_limits<std::uint8_t>::max())
            throw std::logic_error("mir::run: unchecked byte narrowing");
        store(frame, inst.dst, static_cast<std::uint8_t>(value));
        break;
    }
    case Op::Scale: {
        // AST 인터프리터와 같이 각각 반올림되는 곱셈 후 덧셈이다.
        const double r = convert_unit_value(as<double>(arg(frame, inst, 0)), inst.number, inst.offset);
        if (!std::isfinite(r)) {
            fail("overflow", inst.pos, "numeric overflow: the unit conversion result is not a finite f64");
        }
        store(frame, inst.dst, r);
        break;
    }
    case Op::ScaleI32:
        try { store(frame, inst.dst, eval_i32_scale(as<std::int32_t>(arg(frame, inst, 0)), inst.integer, inst.pos)); }
        catch (const Diagnostic& error) {
            hit("panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, error.message);
        }
        break;
    case Op::ScaleI64:
        try { store(frame, inst.dst, eval_i64_scale(as<std::int64_t>(arg(frame, inst, 0)), inst.i64_scale, inst.pos)); }
        catch (const Diagnostic& error) {
            hit("panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, error.message);
        }
        break;
    case Op::DurationFromSeconds: {
        std::int64_t value = 0;
        const auto error = round_duration_seconds(as<double>(arg(frame, inst, 0)), value);
        if (error != DurationError::None) {
            hit(error == DurationError::NonFinite ? "panic.float-overflow" : "panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, std::string(duration_error(error)));
        }
        store(frame, inst.dst, value);
        break;
    }
    case Op::Protect:
        store(frame, inst.dst, Protected{as<std::string>(arg(frame, inst, 0))});
        break;
    case Op::Reveal:
        store(frame, inst.dst, as<Protected>(arg(frame, inst, 0)).bytes);
        break;
    case Op::MakeRange:
        store(frame, inst.dst, I32Range::bounded(as<std::int32_t>(arg(frame, inst, 0)),
                                                 as<std::int32_t>(arg(frame, inst, 1)), inst.integer != 0));
        break;
    case Op::RangeHasNext: {
        const auto& range = as<I32Range>(arg(frame, inst, 0));
        store(frame, inst.dst, range.first < range.past);
        break;
    }
    case Op::RangeTake: {
        auto& cursor = std::get<I32Range>(frame.slots.at(inst.args.at(0)));
        store(frame, inst.dst, static_cast<std::int32_t>(cursor.first++));
        break;
    }
    case Op::MakeArray:
    case Op::RepeatArray:
        make_array(frame, inst);
        break;
    case Op::IndexArray: case Op::TakeElement:
        index_array(frame, inst);
        break;
    case Op::ArraySet:
        array_set(frame, inst);
        break;
    case Op::ArrayDetach: {
        const Value& receiver = arg(frame, inst, 0);
        const auto& shape = array_shape(frame, inst.args[0]);
        if (std::holds_alternative<ObjectHandle>(receiver)) {
            if (inst.dst != inst.args[0]) store(frame, inst.dst, receiver);
            break;
        }
        const auto& src = as<ArrayHandle>(receiver);
        const auto length = static_cast<std::size_t>(shape.length);
        if (src.use_count() == 1 && src->elements.size() == length) {
            if (inst.dst != inst.args[0]) store(frame, inst.dst, src);
            break;
        }
        auto cloned = std::make_shared<ArrayValue>();
        if (src->elements.size() == 1) cloned->elements.assign(length, src->elements.front());
        else cloned->elements = src->elements;
        store(frame, inst.dst, std::move(cloned));
        break;
    }
    case Op::MakeSlice: {
        Value deref_base;
        const Type base_slot_t = frame.function->slots.at(inst.args[0]);
        const Type base_t = base_slot_t.kind == Type::Ref ? frame.image->refs.at(base_slot_t.shape).element : base_slot_t;
        const Value& base = base_slot_t.kind == Type::Ref
            ? (deref_base = *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell))
            : arg(frame, inst, 0);
        const std::int32_t lo = as<std::int32_t>(arg(frame, inst, 1));
        const std::int32_t hi = as<std::int32_t>(arg(frame, inst, 2));
        const bool inclusive = (inst.integer & 1) != 0;
        ArrayHandle arr;
        ObjectHandle obj;
        void* single_cell = nullptr;
        std::int32_t base_offset = 0;
        std::int32_t base_len = 0;
        if (const auto* slice_ptr = std::get_if<SliceValue>(&base)) {
            arr = slice_ptr->array;
            obj = slice_ptr->object;
            single_cell = slice_ptr->single_cell;
            if (obj) obj->retain_gap.finish(obj->children);
            base_offset = slice_ptr->offset;
            base_len = slice_ptr->length;
        } else if (const auto* obj_ptr = std::get_if<ObjectHandle>(&base)) {
            obj = *obj_ptr;
            if (base_t.kind == Type::Array) {
                base_len = frame.image->arrays.at(base_t.shape).length;
            } else {
                obj->retain_gap.finish(obj->children);
                base_len = static_cast<std::int32_t>(obj->children.size());
            }
        } else {
            arr = as<ArrayHandle>(base);
            base_len = frame.image->arrays.at(base_t.shape).length;
        }
        const bool ok = inclusive ? (lo >= 0 && hi >= lo && hi < base_len)
                                  : (lo >= 0 && hi >= lo && hi <= base_len);
        if (!ok) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice range out of bounds");
        }
        const std::int32_t new_len = inclusive ? ((hi - lo) + 1) : (hi - lo);
        if (new_len == 0) single_cell = nullptr;
        store(frame, inst.dst, SliceValue{std::move(arr), std::move(obj), single_cell, base_offset + lo, new_len});
        break;
    }
    case Op::SliceLen:
        store(frame, inst.dst, as<SliceValue>(arg(frame, inst, 0)).length);
        break;
    case Op::SliceIndex: {
        const SliceValue s = as<SliceValue>(arg(frame, inst, 0));
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (idx < 0 || idx >= s.length) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice index out of bounds");
        }
        const std::size_t pos_idx = static_cast<std::size_t>(s.offset) + static_cast<std::size_t>(idx);
        if (s.single_cell) {
            store(frame, inst.dst, *static_cast<const Value*>(s.single_cell));
        } else if (s.object) {
            s.object->retain_gap.finish(s.object->children);
            store(frame, inst.dst, s.object->children.at(pos_idx));
        } else {
            const auto& elems = s.array->elements;
            store(frame, inst.dst, elems.at(elems.size() == 1 ? 0 : pos_idx));
        }
        break;
    }
    case Op::SliceSet: {
        const SliceValue s = as<SliceValue>(arg(frame, inst, 0));
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (idx < 0 || idx >= s.length) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice index out of bounds");
        }
        Value val = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        const std::size_t pos_idx = static_cast<std::size_t>(s.offset) + static_cast<std::size_t>(idx);
        if (s.single_cell) {
            drop_value(std::exchange(*static_cast<Value*>(s.single_cell), std::move(val)));
        } else if (s.object) {
            s.object->retain_gap.finish(s.object->children);
            drop_value(std::exchange(s.object->children.at(pos_idx), std::move(val)));
        } else {
            s.array->elements.at(pos_idx) = std::move(val);
        }
        break;
    }
    case Op::MakeStruct:
        make_struct(frame, inst);
        break;
    case Op::ArcWrap: case Op::ArcClone: {
        Value input_val = operand(frame, inst, 0);
        const auto& input = as<ObjectHandle>(input_val);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        if (inst.op == Op::ArcWrap) {
            handle->arc = std::make_shared<ArcStorage<ObjectHandle>>(input);
        } else {
            handle->arc = input->arc;
            handle->arc->retain();
        }
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::ArcBorrow:
        store(frame, inst.dst, as<ObjectHandle>(arg(frame, inst, 0))->arc->box);
        break;
    case Op::VecLen: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        vector.retain_gap.finish(vector.children);
        store(frame, inst.dst, static_cast<std::int32_t>(vector.children.size()));
        break;
    }
    case Op::VecElement: {
        const auto& entries = as<ObjectHandle>(arg(frame, inst, 0))->children;
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        store(frame, inst.dst, entries.at(static_cast<std::size_t>(index)));
        break;
    }
    case Op::VecIndex: {
        // 배열 첨자처럼 범위를 먼저 검사한다. 원소는 옮기지 않고 빌린다.
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        vector.retain_gap.finish(vector.children);
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        if (index < 0 || static_cast<std::size_t>(index) >= vector.children.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        store(frame, inst.dst, vector.children[static_cast<std::size_t>(index)]);
        break;
    }
    case Op::VecPush: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto growth_failed = [&] {
            hit("panic.vector", inst.pos);
            fail("vector", inst.pos, std::string(vector_growth_error));
        };
        if (entries.size() >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) growth_failed();
        // 확장이 성공하기 전에는 원래 프레임의 원소를 비우지 않는다.
        try { entries.push_back(arg(frame, inst, 1)); }
        catch (const std::bad_alloc&) { growth_failed(); }
        if (salus::mir::arg_transfers_ownership(*frame.image, *frame.function, inst, 1)) {
            take(frame, inst.args[1]);
        }
        break;
    }
    case Op::VecSet: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        Value value = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        drop_value(std::exchange(entries[static_cast<std::size_t>(index)], std::move(value)));
        break;
    }
    case Op::VecRemove:
    case Op::VecSwapRemove: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto index = static_cast<std::size_t>(as<std::int32_t>(arg(frame, inst, 1)));
        if (index >= entries.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        Value value = std::move(entries[index]);
        if (inst.op == Op::VecSwapRemove) {
            if (index + 1 < entries.size()) entries[index] = std::move(entries.back());
            entries.pop_back();
        } else {
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
        }
        if (inst.dst == none) drop_value(std::move(value));
        else store(frame, inst.dst, std::move(value));
        break;
    }
    case Op::VecRetainKeep: case Op::VecRetainReject: case Op::VecRetainFinish: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        if (inst.op == Op::VecRetainFinish) {
            vector.retain_gap.finish(vector.children);
        } else {
            const auto index = static_cast<std::size_t>(as<std::int32_t>(arg(frame, inst, 1)));
            if (inst.op == Op::VecRetainKeep) {
                vector.retain_gap.keep(vector.children, index);
            } else {
                Value rejected = vector.retain_gap.reject(vector.children, index);
                if (inst.dst == none) drop_value(std::move(rejected));
                else store(frame, inst.dst, std::move(rejected));
            }
        }
        break;
    }
    case Op::Field:
        field(frame, inst);
        break;
    case Op::TakeField:
        take_field(frame, inst);
        break;
    case Op::StoreField: {
        Object& object = struct_operand(frame, inst);
        Value value = operand(frame, inst, 1);
        hit("mir.bind", inst.pos);
        drop_value(std::exchange(object.children[inst.target], std::move(value)));
        break;
    }
    case Op::Drop:
        // 각 슬롯의 값을 해제하기 직전에 그 슬롯을 비운다.
        cleanup(inst.args.size(), [&](std::size_t i) { drop_value(operand(frame, inst, i)); });
        break;
    case Op::ChannelNew: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t capacity = as<std::int32_t>(arg(frame, inst, 0));
        if (capacity <= 0) session_->scheduler.fail("channel", inst.pos, "channel capacity must be positive");
        const std::int32_t handle = session_->alloc_handle();
        session_->channels.emplace(handle, std::make_shared<coop::Channel>(capacity));
        store(frame, inst.dst, handle);
        break;
    }
    case Op::Send:
    case Op::Receive:
    case Op::ScopeJoin:
    case Op::NextJob:
    case Op::ScopeClose:
    case Op::SleepUntil:
        throw std::logic_error("mir::run: suspending task operation in synchronous step");
    case Op::ScopeOpen: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t handle = session_->alloc_handle();
        session_->groups.emplace(handle, session_->scheduler.open_scope(std::nullopt, inst.pos));
        opened_scopes_.push_back(handle);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::TimedOpen: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t deadline = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t handle = session_->alloc_handle();
        session_->groups.emplace(handle, session_->scheduler.open_scope(deadline, inst.pos));
        opened_scopes_.push_back(handle);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::ClockNow:
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        store(frame, inst.dst, session_->scheduler.now());
        break;
    case Op::CellAddress: {
        auto& source = frame.slots.at(inst.args.front());
        auto& cell = inst.target == none ? source : std::get<ObjectHandle>(source)->children.at(inst.target);
        store(frame, inst.dst, RawPtrValue{&cell});
        break;
    }
    case Op::CellRead:
        store(frame, inst.dst, *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell));
        break;
    case Op::CellWrite: {
        Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        Value next = operand(frame, inst, 1);
        drop_value(std::exchange(*cell, std::move(next)));
        break;
    }
    case Op::CellSwap: {
        Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        Value next = operand(frame, inst, 1);
        Value old = std::exchange(*cell, std::move(next));
        store(frame, inst.dst, std::move(old));
        break;
    }
    case Op::RefAddress: {
        store(frame, inst.dst, RawPtrValue{&frame.slots.at(inst.args.front()), {}, {}, 0, 1});
        break;
    }
    case Op::RefField: {
        const Type base_t = frame.function->slots.at(inst.args.front());
        ObjectHandle obj = base_t.kind == Type::Ref
            ? as<ObjectHandle>(*static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell))
            : as<ObjectHandle>(arg(frame, inst, 0));
        store(frame, inst.dst, RawPtrValue{&obj->children.at(inst.target), {}, obj, static_cast<std::int32_t>(inst.target), 1});
        break;
    }
    case Op::RefIndex: {
        const Type raw_t = frame.function->slots.at(inst.args.front());
        const bool from_ref = raw_t.kind == Type::Ref;
        Value* container_cell = from_ref ? static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell)
                                         : &frame.slots.at(inst.args.front());
        const Type seq_t = from_ref ? frame.image->refs.at(raw_t.shape).element : raw_t;
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (seq_t.kind == Type::Slice) {
            const auto& sl = as<SliceValue>(*container_cell);
            if (idx < 0 || idx >= sl.length) {
                hit("panic.index", inst.pos);
                fail("index", inst.pos, "slice index out of bounds");
            }
            const auto pos_idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(idx);
            const auto rem = static_cast<std::size_t>(sl.length - idx);
            if (sl.single_cell) {
                store(frame, inst.dst, RawPtrValue{sl.single_cell, {}, {}, 0, 1});
            } else if (sl.object) {
                sl.object->retain_gap.finish(sl.object->children);
                store(frame, inst.dst, RawPtrValue{&sl.object->children.at(pos_idx), {}, sl.object, static_cast<std::int32_t>(pos_idx), 1});
            } else {
                const auto& arr = sl.array;
                const auto phys = arr->elements.size() == 1 ? 0 : pos_idx;
                store(frame, inst.dst, RawPtrValue{&arr->elements.at(phys), arr, {}, static_cast<std::int32_t>(pos_idx), rem});
            }
        } else if (seq_t.kind == Type::Struct) {
            auto& vec_obj = as<ObjectHandle>(*container_cell);
            auto& vec = *vec_obj;
            vec.retain_gap.finish(vec.children);
            if (idx < 0 || static_cast<std::size_t>(idx) >= vec.children.size()) {
                hit("panic.index", inst.pos);
                fail("index", inst.pos, std::string(vector_index_error));
            }
            store(frame, inst.dst, RawPtrValue{&vec.children.at(static_cast<std::size_t>(idx)), {}, vec_obj, idx, 1});
        } else {
            const auto& ash = frame.image->arrays.at(seq_t.shape);
            if (idx < 0 || idx >= ash.length) {
                hit("panic.index", inst.pos);
                fail("bounds", inst.pos, "array index out of bounds");
            }
            const auto rem = static_cast<std::size_t>(ash.length - idx);
            if (auto* obj = std::get_if<ObjectHandle>(container_cell)) {
                store(frame, inst.dst, RawPtrValue{&(*obj)->children.at(static_cast<std::size_t>(idx)), {}, *obj, idx, rem});
            } else {
                auto& arr = std::get<ArrayHandle>(*container_cell);
                if ((inst.integer & 1) != 0 && (arr.use_count() > 1 || (arr->elements.size() == 1 && ash.length > 1))) {
                    auto copy = std::make_shared<ArrayValue>();
                    if (arr->elements.size() == 1 && ash.length > 1) {
                        copy->elements.assign(static_cast<std::size_t>(ash.length), arr->elements.front());
                    } else {
                        copy->elements = arr->elements;
                    }
                    arr = std::move(copy);
                }
                const auto phys = arr->elements.size() == 1 ? 0 : static_cast<std::size_t>(idx);
                store(frame, inst.dst, RawPtrValue{&arr->elements.at(phys), arr, {}, idx, rem});
            }
        }
        break;
    }
    case Op::RefRead: {
        const Type src_t = frame.function->slots.at(inst.args.front());
        const Value& raw = src_t.kind == Type::Struct
            ? arg(frame, inst, 0)
            : *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        const bool borrow_only = frame.image->owns(frame.function->slots.at(inst.dst)) &&
                                 !salus::mir::is_owner_slot(*frame.function, inst.dst);
        store(frame, inst.dst, borrow_only ? raw : clone_copy_value(raw));
        break;
    }
    case Op::RefWrite: {
        const Type target_t = frame.function->slots.at(inst.args.front());
        if (target_t.kind == Type::Struct) {
            ObjectHandle dst = as<ObjectHandle>(arg(frame, inst, 0));
            Value next = operand(frame, inst, 1);
            hit("mir.bind", inst.pos);
            ObjectHandle src = std::exchange(std::get<ObjectHandle>(next), nullptr);
            if (dst && src) {
                std::swap(dst->children, src->children);
                std::swap(dst->resource, src->resource);
                std::swap(dst->sync_resource, src->sync_resource);
                std::swap(dst->retain_gap, src->retain_gap);
                std::swap(dst->created, src->created);
                src->type = dst->type;
                src->released = false;
                drop_value(Value{std::move(src)});
            }
        } else {
            Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
            Value next = operand(frame, inst, 1);
            hit("mir.bind", inst.pos);
            drop_value(std::exchange(*cell, std::move(next)));
        }
        break;
    }
    case Op::RawPtrFromRef: {
        const Type src_t = frame.function->slots.at(inst.args.front());
        if (src_t.kind == Type::Struct) {
            const ObjectHandle& obj = as<ObjectHandle>(arg(frame, inst, 0));
            RawPtrValue rp;
            if (obj) {
                rp.cell = obj.get();
                rp.object = obj;
                rp.extent = 1;
                rp.direct_struct = true;
            }
            store(frame, inst.dst, std::move(rp));
        } else {
            store(frame, inst.dst, as<RawPtrValue>(arg(frame, inst, 0)));
        }
        break;
    }
    case Op::RawPtrNull:
        store(frame, inst.dst, RawPtrValue{});
        break;
    case Op::RawPtrIsNull:
        store(frame, inst.dst, as<RawPtrValue>(arg(frame, inst, 0)).cell == nullptr);
        break;
    case Op::RawPtrRead: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer dereference");
        }
        if (rp.direct_struct) {
            ObjectHandle obj = rp.object.lock();
            if (!obj) {
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer dereference");
            }
            store(frame, inst.dst, clone_copy_value(Value{std::move(obj)}));
        } else {
            store(frame, inst.dst, clone_copy_value(*static_cast<const Value*>(rp.cell)));
        }
        break;
    }
    case Op::RawPtrWrite: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer dereference");
        }
        Value next = operand(frame, inst, 1);
        hit("mir.bind", inst.pos);
        if (rp.direct_struct) {
            ObjectHandle dst = rp.object.lock();
            if (!dst) {
                drop_value(std::move(next));
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer dereference");
            }
            ObjectHandle src = std::exchange(std::get<ObjectHandle>(next), nullptr);
            if (src) {
                std::swap(dst->children, src->children);
                std::swap(dst->resource, src->resource);
                std::swap(dst->sync_resource, src->sync_resource);
                std::swap(dst->retain_gap, src->retain_gap);
                std::swap(dst->created, src->created);
                src->type = dst->type;
                src->released = false;
                drop_value(Value{std::move(src)});
            }
        } else {
            drop_value(std::exchange(*static_cast<Value*>(rp.cell), std::move(next)));
        }
        break;
    }
    case Op::SliceFromRawParts: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        const std::uint64_t len_u64 = as<std::uint64_t>(arg(frame, inst, 1));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer passed to slice::from_raw_parts");
        }
        if (len_u64 > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice::from_raw_parts length exceeds i32 range");
        }
        if (rp.extent == 0 || len_u64 > static_cast<std::uint64_t>(rp.extent)) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice::from_raw_parts length exceeds accessible extent");
        }
        const auto len = static_cast<std::int32_t>(len_u64);
        if (len == 0) {
            store(frame, inst.dst, SliceValue{});
        } else if (rp.direct_struct) {
            ObjectHandle obj = rp.object.lock();
            if (!obj) {
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer passed to slice::from_raw_parts");
            }
            auto arr = std::make_shared<ArrayValue>();
            arr->elements.push_back(Value{std::move(obj)});
            store(frame, inst.dst, SliceValue{std::move(arr), {}, nullptr, 0, 1});
        } else if (ObjectHandle obj = rp.object.lock()) {
            store(frame, inst.dst, SliceValue{{}, std::move(obj), nullptr, rp.offset, len});
        } else if (ArrayHandle arr = rp.array.lock()) {
            store(frame, inst.dst, SliceValue{std::move(arr), {}, nullptr, rp.offset, len});
        } else {
            store(frame, inst.dst, SliceValue{{}, {}, rp.cell, 0, 1});
        }
        break;
    }
    case Op::FnRef: {
        store(frame, inst.dst, FnRefValue{frame.image, inst.target, frame.retained, frame.revision});
        break;
    }
    case Op::MutexNew: {
        Value payload = operand(frame, inst, 0);
        auto state = std::make_shared<salus::MutexState<Value>>();
        state->payload = std::move(payload);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        handle->sync_resource = std::make_unique<VmMutexObjResource>(std::move(state));
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::RwLockNew: {
        Value payload = operand(frame, inst, 0);
        auto state = std::make_shared<salus::RwLockState<Value>>();
        state->payload = std::move(payload);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        handle->sync_resource = std::make_unique<VmRwLockObjResource>(std::move(state));
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::MutexIsPoisoned: {
        const auto& mtx = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmMutexObjResource*>(mtx->sync_resource.get())->state;
        store(frame, inst.dst, state->is_poisoned());
        break;
    }
    case Op::MutexClearPoison: {
        const auto& mtx = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmMutexObjResource*>(mtx->sync_resource.get())->state;
        state->clear_poison();
        break;
    }
    case Op::RwLockIsPoisoned: {
        const auto& rw = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmRwLockObjResource*>(rw->sync_resource.get())->state;
        store(frame, inst.dst, state->is_poisoned());
        break;
    }
    case Op::RwLockClearPoison: {
        const auto& rw = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmRwLockObjResource*>(rw->sync_resource.get())->state;
        state->clear_poison();
        break;
    }
    case Op::MutexLock:
    case Op::MutexTryLock:
    case Op::MutexIntoInner:
    case Op::RwLockRead:
    case Op::RwLockTryRead:
    case Op::RwLockWrite:
    case Op::RwLockTryWrite:
    case Op::RwLockIntoInner: {
        const Type res_type = frame.function->slots.at(inst.dst);
        const auto& res_shape = frame.image->structures.at(res_type.shape);
        const Type ok_type = res_shape.variants.at(0).at(1);
        const Type err_type = res_shape.variants.at(1).at(1);
        const bool is_into = inst.op == Op::MutexIntoInner || inst.op == Op::RwLockIntoInner;
        Value consumed_lock;
        if (is_into) consumed_lock = operand(frame, inst, 0);
        const ObjectHandle& lock_obj =
            is_into ? as<ObjectHandle>(consumed_lock) : as<ObjectHandle>(arg(frame, inst, 0));
        salus::LockStatus st = salus::LockStatus::Ok;
        Value ok_val;
        if (inst.op == Op::MutexLock || inst.op == Op::MutexTryLock) {
            auto state = static_cast<VmMutexObjResource*>(lock_obj->sync_resource.get())->state;
            st = inst.op == Op::MutexTryLock ? state->try_lock() : state->lock();
            if (st == salus::LockStatus::Deadlock)
                fail("sync", inst.pos, "Mutex re-entrant lock deadlock on current thread");
            if (st == salus::LockStatus::Ok) {
                auto guard = std::make_shared<Object>();
                guard->origin = frame.image;
                guard->retained = frame.retained;
                guard->type = ok_type;
                guard->created = inst.pos;
                guard->sync_resource = std::make_unique<VmMutexGuardResource>(std::move(state));
                ok_val = std::move(guard);
            }
        } else if (inst.op == Op::MutexIntoInner) {
            auto state = static_cast<VmMutexObjResource*>(lock_obj->sync_resource.get())->state;
            st = state->take_if_unpoisoned(ok_val);
            drop_value(std::move(consumed_lock));
        } else if (inst.op == Op::RwLockIntoInner) {
            auto state = static_cast<VmRwLockObjResource*>(lock_obj->sync_resource.get())->state;
            st = state->take_if_unpoisoned(ok_val);
            drop_value(std::move(consumed_lock));
        } else {
            auto state = static_cast<VmRwLockObjResource*>(lock_obj->sync_resource.get())->state;
            const bool write = inst.op == Op::RwLockWrite || inst.op == Op::RwLockTryWrite;
            if (inst.op == Op::RwLockRead) st = state->read();
            else if (inst.op == Op::RwLockTryRead) st = state->try_read();
            else if (inst.op == Op::RwLockWrite) st = state->write();
            else st = state->try_write();
            if (st == salus::LockStatus::Deadlock)
                fail("sync", inst.pos, "RwLock re-entrant deadlock while write lock held on current thread");
            if (st == salus::LockStatus::Ok) {
                auto guard = std::make_shared<Object>();
                guard->origin = frame.image;
                guard->retained = frame.retained;
                guard->type = ok_type;
                guard->created = inst.pos;
                if (write) guard->sync_resource = std::make_unique<VmRwLockWriteGuardResource>(std::move(state));
                else guard->sync_resource = std::make_unique<VmRwLockReadGuardResource>(std::move(state));
                ok_val = std::move(guard);
            }
        }
        auto res_obj = std::make_shared<Object>();
        res_obj->origin = frame.image;
        res_obj->retained = frame.retained;
        res_obj->type = res_type;
        res_obj->created = inst.pos;
        if (st == salus::LockStatus::Ok) {
            res_obj->children = {static_cast<std::int32_t>(0), std::move(ok_val)};
        } else {
            auto err_obj = std::make_shared<Object>();
            err_obj->origin = frame.image;
            err_obj->retained = frame.retained;
            err_obj->type = err_type;
            err_obj->created = inst.pos;
            err_obj->children = {static_cast<std::int32_t>(st == salus::LockStatus::Poisoned ? 0 : 1)};
            res_obj->children = {static_cast<std::int32_t>(1), std::move(err_obj)};
        }
        store(frame, inst.dst, std::move(res_obj));
        break;
    }
    case Op::GuardGet: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        store(frame, inst.dst, res->get_payload());
        break;
    }
    case Op::GuardSet: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        Value next = operand(frame, inst, 1);
        drop_value(res->swap_payload(std::move(next)));
        break;
    }
    case Op::GuardReplace: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        Value next = operand(frame, inst, 1);
        store(frame, inst.dst, res->swap_payload(std::move(next)));
        break;
    }
    case Op::SecretNew: {
        const Type src_t = frame.function->slots.at(inst.args.at(0));
        std::vector<std::uint8_t> bytes;
        const auto copy_scalar_le = [&](auto v) {
            bytes.resize(sizeof(v));
            std::memcpy(bytes.data(), &v, sizeof(v));
        };
        if (src_t == Type::Text) {
            const std::string& s = as<std::string>(arg(frame, inst, 0));
            bytes.assign(reinterpret_cast<const std::uint8_t*>(s.data()),
                         reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
            if (inst.integer != 0) {
                std::string moved = as<std::string>(take(frame, inst.args.at(0)));
                if (!moved.empty()) {
                    crypto_wipe(moved.data(), moved.size());
                    std::atomic_signal_fence(std::memory_order_seq_cst);
                }
            }
        } else if (src_t.kind == Type::Struct) {
            Value moved = operand(frame, inst, 0);
            auto obj = as<ObjectHandle>(moved);
            if (obj && obj->resource) {
                (void)salus::live_io::extract_and_wipe_bytes(obj->resource.get(), bytes);
            }
            drop_value(std::move(moved));
        } else if (src_t.kind == Type::Array) {
            const auto& arr = as<ArrayHandle>(arg(frame, inst, 0));
            const std::size_t n = static_cast<std::size_t>(frame.image->arrays.at(src_t.shape).length);
            bytes.resize(n, 0u);
            if (arr && !arr->elements.empty()) {
                for (std::size_t i = 0; i < n; ++i) {
                    const Value& el = arr->elements.size() == 1 ? arr->elements[0] : arr->elements.at(i);
                    bytes[i] = as<std::uint8_t>(el);
                }
            }
        } else if (src_t == Type::I8) copy_scalar_le(as<std::int8_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U8) copy_scalar_le(as<std::uint8_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I16) copy_scalar_le(as<std::int16_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U16) copy_scalar_le(as<std::uint16_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I32) copy_scalar_le(as<std::int32_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U32) copy_scalar_le(as<std::uint32_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I64) copy_scalar_le(as<std::int64_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U64 || src_t == Type::USize) copy_scalar_le(as<std::uint64_t>(arg(frame, inst, 0)));
        else throw std::logic_error("mir::run: unsupported SecretNew operand");
        const Type dst_t = frame.function->slots.at(inst.dst);
        auto obj = std::make_shared<Object>();
        obj->retained = frame.retained;
        obj->origin = frame.image;
        obj->type = dst_t;
        obj->created = inst.pos;
        obj->sync_resource = std::make_unique<VmSecretResource>(std::move(bytes));
        store(frame, inst.dst, std::move(obj));
        break;
    }
    case Op::SecretCtEq: {
        const auto& a = as<ObjectHandle>(arg(frame, inst, 0));
        const auto& b = as<ObjectHandle>(arg(frame, inst, 1));
        const auto* ra = a ? dynamic_cast<const VmSecretResource*>(a->sync_resource.get()) : nullptr;
        const auto* rb = b ? dynamic_cast<const VmSecretResource*>(b->sync_resource.get()) : nullptr;
        const bool eq = ra && rb &&
            salus_rt_crypto_ct_eq_n(
                reinterpret_cast<const char*>(ra->bytes.data()), static_cast<std::int64_t>(ra->bytes.size()),
                reinterpret_cast<const char*>(rb->bytes.data()), static_cast<std::int64_t>(rb->bytes.size())) != 0;
        store(frame, inst.dst, eq);
        break;
    }
    case Op::SecretByteLen: {
        const auto& s = as<ObjectHandle>(arg(frame, inst, 0));
        const auto* r = s ? dynamic_cast<const VmSecretResource*>(s->sync_resource.get()) : nullptr;
        const std::size_t n = r ? r->bytes.size() : 0u;
        const std::int32_t clamped = n > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())
            ? std::numeric_limits<std::int32_t>::max()
            : static_cast<std::int32_t>(n);
        store(frame, inst.dst, clamped);
        break;
    }
    case Op::SecretTryMlock: {
        const auto& s = as<ObjectHandle>(arg(frame, inst, 0));
        auto* r = s ? dynamic_cast<VmSecretResource*>(s->sync_resource.get()) : nullptr;
        store(frame, inst.dst, r && r->try_mlock());
        break;
    }
    case Op::PatientIdNew: {
        const Type src_t = frame.function->slots.at(inst.args.at(0));
        const std::string_view raw = src_t == Type::Phi
            ? std::string_view(as<Protected>(arg(frame, inst, 0)).bytes)
            : std::string_view(as<std::string>(arg(frame, inst, 0)));
        const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        std::size_t lo = 0, hi = raw.size();
        while (lo < hi && is_ws(raw[lo])) ++lo;
        while (hi > lo && is_ws(raw[hi - 1])) --hi;
        store(frame, inst.dst, Protected{std::string(raw.substr(lo, hi - lo))});
        break;
    }
    case Op::PatientIdEq: {
        const auto trim = [](std::string_view sv) {
            const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
            while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1);
            while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1);
            return sv;
        };
        const std::string_view na = trim(as<Protected>(arg(frame, inst, 0)).bytes);
        const std::string_view nb = trim(as<Protected>(arg(frame, inst, 1)).bytes);
        const bool eq = !na.empty() && !nb.empty() &&
            salus_rt_crypto_ct_eq_n(na.data(), static_cast<std::int64_t>(na.size()),
                                    nb.data(), static_cast<std::int64_t>(nb.size())) != 0;
        store(frame, inst.dst, eq);
        break;
    }
    case Op::PatientIdIsEmpty: {
        std::string_view sv = as<Protected>(arg(frame, inst, 0)).bytes;
        const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1);
        while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1);
        store(frame, inst.dst, sv.empty());
        break;
    }
    case Op::AtomicNew: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t initial = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t handle = session_->alloc_handle();
        session_->atomics.try_emplace(handle, initial);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::AtomicLoad: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, session_->scheduler.load(session_->atomics.at(cell), inst.pos, true).sync());
        break;
    }
    case Op::AtomicStore: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
        std::optional<std::int32_t> previous;
        session_->scheduler.store(session_->atomics.at(cell), value, inst.pos, true, debugger_ ? &previous : nullptr).sync();
        if (previous && *previous != value) {
            const DebugSite at{task_, frame.debug_id, frames_.size(), inst.pos, false, &inst, frame.revision,
                               debugger_->stop_started()};
            debugger_->data_change(at, cell, *previous, value, [this, &inst] { return debug_stack(inst.pos); });
        }
        break;
    }
    case Op::JumpExpired:
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        if (session_->groups.at(as<std::int32_t>(arg(frame, inst, 0)))->expired) {
            next = inst.target;
        }
        break;
    case Op::JumpCancelled:
        if (cancellation_) {
            next = inst.target;
        }
        break;
    case Op::Spawn: case Op::SpawnJob:
        spawn(frame, inst);
        break;
    case Op::Supervise: {
        const std::int32_t max_restarts = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t within_ticks = as<std::int32_t>(arg(frame, inst, 1));
        if (max_restarts < 0) fail("supervisor", inst.pos, "supervisor max_restarts must be non-negative");
        if (within_ticks < 0) fail("supervisor", inst.pos, "supervisor within_ticks must be non-negative");
        if (inst.target >= frame.image->functions.size() || inst.secondary_target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: supervise target out of range");
        }
        const Module& origin = *frame.image;
        const Index child_idx = inst.target;
        const Index fail_idx = inst.secondary_target;
        const Index dst = inst.dst;
        std::vector<Value> child_args;
        for (std::size_t i = 2; i < inst.args.size(); ++i) child_args.push_back(operand(frame, inst, i));
        struct SuperviseArgsGuard {
            Machine& vm;
            std::vector<Value>& args;
            ~SuperviseArgsGuard() {
                for (Value& v : args) vm.drop_value(std::move(v));
            }
        } sup_guard{*this, child_args};
        const auto clone_args = [&]() {
            std::vector<Value> out;
            out.reserve(child_args.size());
            for (const Value& v : child_args) {
                if (const auto* obj = std::get_if<ObjectHandle>(&v); obj && *obj && (*obj)->arc) {
                    auto copy = std::make_shared<Object>();
                    copy->origin = (*obj)->origin;
                    copy->retained = (*obj)->retained;
                    copy->type = (*obj)->type;
                    copy->created = (*obj)->created;
                    copy->arc = (*obj)->arc;
                    copy->arc->retain();
                    out.push_back(std::move(copy));
                } else {
                    out.push_back(v);
                }
            }
            return out;
        };

        std::deque<std::int32_t> failures;
        std::int32_t attempt = 0;
        bool succeeded = false;
        const std::size_t base = frames_.size();
        while (true) {
            ++attempt;
            bool failed = false;
            auto prev_notifier = std::move(panic_notifier_);
            panic_notifier_ = [this, &origin, fail_idx, attempt]() {
                const std::size_t notify_base = frames_.size();
                push_frame(origin, fail_idx, none);
                frames_.back().slots[0] = Value{attempt};
                run_frames(notify_base);
            };
            try {
                auto attempt_args = clone_args();
                push_frame(origin, child_idx, none);
                for (std::size_t i = 0; i < attempt_args.size(); ++i)
                    frames_.back().slots[i] = std::move(attempt_args[i]);
                run_frames(base);
                succeeded = true;
            } catch (const Diagnostic&) {
                failed = true;
            }
            panic_notifier_ = std::move(prev_notifier);
            if (!failed) break;
            const std::int32_t now = session_ ? session_->scheduler.now() : 0;
            failures.push_back(now);
            while (!failures.empty() && (now - failures.front()) > within_ticks) failures.pop_front();
            if (max_restarts == 0 || static_cast<std::int32_t>(failures.size()) > max_restarts) {
                succeeded = false;
                break;
            }
        }
        // `frames_` may have reallocated during child execution; re-fetch current frame.
        store(frames_.back(), dst, succeeded);
        break;
    }
    case Op::ExternCall: {
        if (inst.target < frame.image->externs.size()) {
            const auto& ext = frame.image->externs[inst.target];
            if (try_eval_builtin_crypto_extern(frame, inst, ext)) break;
        }
        const std::string callee_name =
            inst.target < frame.image->externs.size() ? frame.image->externs[inst.target].name : "";
        fail("ffi", inst.pos,
             "extern \"C\" call `" + callee_name +
             "` requires native compilation (salus build); AST/MIR interpreters do not execute C FFI");
    }
    case Op::Call: {
        hit("mir.call", inst.pos);
        if (inst.target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: call target out of range");
        }
        const Function& callee = frame.image->functions[inst.target];
        const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
        if (frames_.size() >= static_cast<std::size_t>(limit)) {
            fail("recursion", inst.pos, "recursion limit of " + std::to_string(limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: call arity mismatch for `" + callee.name + "`");
        }
        frame.pc = next;
        push_frame(*frame.image, inst.target, inst.dst, inst.local_closure_call ? frame.retained : nullptr);
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            callee_frame.slots[i] = operand(frame, inst, i);
        }
        return;
    }
    case Op::CallIndirect: {
        hit("mir.call", inst.pos);
        const FnRefValue fn_ref = as<FnRefValue>(arg(frame, inst, 0));
        if (!fn_ref.image || fn_ref.function >= fn_ref.image->functions.size()) {
            throw std::logic_error("mir::run: indirect call target out of range");
        }
        const Module& callee_image = *fn_ref.image;
        const Function& callee = callee_image.functions[fn_ref.function];
        const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
        if (frames_.size() >= static_cast<std::size_t>(limit)) {
            fail("recursion", inst.pos, "recursion limit of " + std::to_string(limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != 1 + callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: indirect call arity mismatch for `" + callee.name + "`");
        }
        frame.pc = next;
        push_frame(callee_image, fn_ref.function, inst.dst, fn_ref.retained);
        Frame& caller_frame = frames_[frames_.size() - 2];
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < callee.parameters; ++i) {
            callee_frame.slots[i] = operand(caller_frame, inst, 1 + i, &callee);
        }
        return;
    }
    case Op::Print:
        print(frame, inst, arg(frame, inst, 0));
        break;
    case Op::Format:
        format(frame, inst);
        break;
    case Op::MakePoint: {
        if (inst.args.size() != 3) {
            throw std::logic_error("mir::run: make_point expects three operands");
        }
        Point p{as<double>(arg(frame, inst, 0)), as<double>(arg(frame, inst, 1)),
                as<double>(arg(frame, inst, 2))};
        store(frame, inst.dst, p);
        break;
    }
    case Op::AffineFlip:
        store(frame, inst.dst, Affine{});
        break;
    case Op::ApplyAffine: {
        hit("mir.arithmetic", inst.pos);
        (void)as<Affine>(arg(frame, inst, 0));
        const Point& p = as<Point>(arg(frame, inst, 1));
        Point r{-p[0], -p[1], p[2]};
        store(frame, inst.dst, r);
        break;
    }
    case Op::Distance: {
        hit("mir.arithmetic", inst.pos);
        const Point& a = as<Point>(arg(frame, inst, 0));
        const Point& b = as<Point>(arg(frame, inst, 1));
        const double d = salus_hypot3(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
        if (!std::isfinite(d)) {
            fail("overflow", inst.pos, "numeric overflow: the distance is not a finite f64");
        }
        store(frame, inst.dst, d);
        break;
    }
    case Op::Audit: {
        const std::string& reason = as<std::string>(arg(frame, inst, 0));
        const bool is_phi = inst.text == "phi_reveal";
        if (is_phi) {
            if (const char* err = salus::validate_phi_reveal_reason(reason)) {
                fail("panic", inst.pos, err);
            }
        }
        const std::string masked_label = "<masked>";
        const std::string& recorded = (!is_phi && mask_output_) ? masked_label : reason;
        std::string sink_err;
        if (!salus::write_structured_audit_sink(is_phi ? "phi_reveal" : "trace_audit", recorded, &sink_err)) {
            fail("panic", inst.pos, sink_err);
        }
        out_.flush();
        audit_ << salus::audit_line(recorded);
        audit_.flush();
        break;
    }
    case Op::DevBreakpointIf:
        if (as<bool>(arg(frame, inst, 0))) hit("dev.breakpoint", inst.pos);
        break;
    case Op::DevTrace:
        (void)as<std::string>(arg(frame, inst, 0));
        hit("dev.trace", inst.pos);
        break;
    case Op::LiveIo: {
        live_io::Scalars scalars{};
        live_io::Resources resources{};
        std::string_view text;
        std::string_view extra;
        bool has_text = false;
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            const Value& value = arg(frame, inst, i);
            if (const auto* scalar = std::get_if<std::int32_t>(&value)) scalars[i] = *scalar;
            else if (const auto* object = std::get_if<ObjectHandle>(&value)) resources[i] = (*object)->resource.get();
            else {
                if (!has_text) { text = as<std::string>(value); has_text = true; }
                else extra = as<std::string>(value);
            }
        }
        const auto op = static_cast<live_io::Op>(inst.integer);
        if (live_io::may_block(op)) out_.flush();
        try {
            auto result = live_io::call(op, scalars, resources, text, extra);
            store_live_io_result(frame, inst, std::move(result));
        } catch (const live_io::Error& error) {
            fail("binary_io", inst.pos, error.what());
        } catch (const std::bad_alloc&) {
            fail("binary_io", inst.pos, "binary I/O allocation failed");
        }
        break;
    }
    case Op::ReadLine: {
        out_.flush(); // 블로킹하기 전에 프롬프트가 보이게 한다.
        if (before_input_) (*before_input_)();
        std::string line;
        bool read = false;
        if (debugger_ && debugger_->watches_reading()) {
            // 읽는 동안의 위치와 스택을 디버거에 알린다(정지가 아니므로 순번을 세지 않는다). 입력을 기다리던 자리에서 끝난
            // 세션을 기록하거나 그 자리까지 재생한다(mir.hpp의 Debugger::reading).
            const DebugSite at{task_, frame.debug_id, frames_.size(), inst.pos, false, &inst, frame.revision,
                               debugger_->stops()};
            const DebugStack stack = [this, pos = inst.pos] { return debug_stack(pos); };
            struct Reading {
                Debugger& debugger;
                ~Reading() { debugger.reading(nullptr, nullptr); }
            };
            debugger_->reading(&at, &stack);
            const Reading scope{*debugger_};
            read = salus::read_text_line(input_stream(), line);
        } else read = salus::read_text_line(input_stream(), line);
        if (!read) {
            fail("input", inst.pos, "cannot read a UTF-8 input line");
        }
        store(frame, inst.dst, std::move(line));
        break;
    }
    case Op::TextField: {
        // 어떤 슬롯에든 덮어써 저장하기 전에 뷰를 소유 문자열로 복사한다.
        std::string field(salus::text_field(as<std::string>(arg(frame, inst, 0)),
                                            as<std::string>(arg(frame, inst, 1)),
                                            as<std::int32_t>(arg(frame, inst, 2))));
        store(frame, inst.dst, std::move(field));
        break;
    }
    case Op::TextFieldCount: {
        const std::int32_t count = salus::text_field_count(as<std::string>(arg(frame, inst, 0)),
                                                           as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, count);
        break;
    }
    case Op::TextByteLen: {
        const std::int32_t length = salus::text_byte_len(as<std::string>(arg(frame, inst, 0)));
        store(frame, inst.dst, length);
        break;
    }
    case Op::TextContainsOnly: {
        const bool only = salus::text_contains_only(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, only);
        break;
    }
    case Op::TextTrim: {
        store(frame, inst.dst, std::string(salus::text_trim(as<std::string>(arg(frame, inst, 0)))));
        break;
    }
    case Op::TextContains: {
        store(frame, inst.dst, salus::text_contains(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextStartsWith: {
        store(frame, inst.dst, salus::text_starts_with(as<std::string>(arg(frame, inst, 0)),
                                                       as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextEndsWith: {
        store(frame, inst.dst, salus::text_ends_with(as<std::string>(arg(frame, inst, 0)),
                                                     as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextReplace: {
        store(frame, inst.dst, salus::text_replace(as<std::string>(arg(frame, inst, 0)),
                                                   as<std::string>(arg(frame, inst, 1)),
                                                   as<std::string>(arg(frame, inst, 2))));
        break;
    }
    case Op::TextByteAt: {
        store(frame, inst.dst, salus::text_byte_at(as<std::string>(arg(frame, inst, 0)),
                                                   as<std::int32_t>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextSlice: {
        store(frame, inst.dst, salus::text_slice(as<std::string>(arg(frame, inst, 0)),
                                                 as<std::int32_t>(arg(frame, inst, 1)),
                                                 as<std::int32_t>(arg(frame, inst, 2))));
        break;
    }
    case Op::TextIndexOf: {
        store(frame, inst.dst, salus::text_index_of(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::CodeValid:
        store(frame, inst.dst, salus::native::is_valid_terminology_code(as<std::string>(arg(frame, inst, 0)), inst.integer));
        break;
    case Op::TextParseIntOk: {
        const bool ok = salus::text_parse_int_ok(as<std::string>(arg(frame, inst, 0)),
                                                 static_cast<std::int32_t>(inst.integer));
        store(frame, inst.dst, ok);
        break;
    }
    case Op::TextParseIntValue: {
        const std::int64_t val = salus::text_parse_int_value(as<std::string>(arg(frame, inst, 0)),
                                                             static_cast<std::int32_t>(inst.integer));
        switch (inst.integer) {
        case 0: store(frame, inst.dst, static_cast<std::uint8_t>(val)); break;
        case 1: store(frame, inst.dst, static_cast<std::uint16_t>(val)); break;
        case 2: store(frame, inst.dst, static_cast<std::uint32_t>(val)); break;
        case 3: store(frame, inst.dst, static_cast<std::int32_t>(val)); break;
        case 4: store(frame, inst.dst, val); break;
        case 5: store(frame, inst.dst, std::bit_cast<float>(static_cast<std::uint32_t>(val))); break;
        case 6: store(frame, inst.dst, static_cast<std::int8_t>(val)); break;
        case 7: store(frame, inst.dst, static_cast<std::int16_t>(val)); break;
        default: throw std::logic_error("invalid scalar kind in MIR VM");
        }
        break;
    }
    case Op::IntUnitConvertOk: {
        const bool round = inst.args.size() == 2;
        const std::int32_t mode = round ? as<std::int32_t>(arg(frame, inst, 1)) : 0;
        const std::int32_t overflow = static_cast<std::int32_t>(inst.integer);
        const Value& raw = arg(frame, inst, 0);
        bool ok = false;
        if (std::holds_alternative<std::int64_t>(raw)) {
            std::int64_t out = 0;
            ok = round
                ? eval_int_round_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out);
        } else {
            std::int32_t out = 0;
            ok = round
                ? eval_int_round_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out);
        }
        store(frame, inst.dst, ok);
        break;
    }
    case Op::IntUnitConvertValue: {
        const bool round = inst.args.size() == 2;
        const std::int32_t mode = round ? as<std::int32_t>(arg(frame, inst, 1)) : 0;
        const std::int32_t overflow = static_cast<std::int32_t>(inst.integer);
        const Value& raw = arg(frame, inst, 0);
        if (std::holds_alternative<std::int64_t>(raw)) {
            std::int64_t out = 0;
            (void)(round
                ? eval_int_round_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out));
            store(frame, inst.dst, out);
        } else {
            std::int32_t out = 0;
            (void)(round
                ? eval_int_round_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out));
            store(frame, inst.dst, out);
        }
        break;
    }
    case Op::Guard:
        guard(inst, frame);
        break;
    case Op::Site:
        site(frame, inst);
        break;
    case Op::Branch:
        if (as<bool>(arg(frame, inst, 0))) {
            hit("mir.branch.true", inst.pos);
            next = inst.target;
        } else {
            hit("mir.branch.false", inst.pos);
            next = inst.otherwise;
        }
        break;
    case Op::Jump:
        next = inst.target;
        break;
    case Op::Unreachable:
        throw std::logic_error("entered an unreachable MIR instruction");
    case Op::CancelReturn:
    case Op::Return: {
        // 취소된 호출은 빈 결과를 담는다. 호출자는 그 슬롯을 읽기 전에 토큰을
        // 검사한다. 정상적인 소유 결과는 호출자에게 이전된다.
        if (inst.op == Op::Return) hit("mir.return", inst.pos);
        Value value = inst.args.empty() ? Value{} : operand(frame, inst, 0);
        const Index result_slot = frame.result_slot;
        if (inst.op == Op::Return && frames_.size() == 1 && repl_outputs_ != nullptr) {
            capture_repl_outputs(frame);
        }
        pop_frame(); // `frame`을 무효화한다.
        if (frames_.empty()) {
            final_result_ = std::move(value);
            return;
        }
        store(frames_.back(), result_slot, std::move(value));
        return;
    }
    }
    frame.pc = next;
}

Value Machine::run_task(Index function_index, std::vector<Value> arguments,
                        std::shared_ptr<const CodeRevision> local_image) {
    // 디버그 중인 태스크는 반환, 패닉, 취소 중 어떤 방식으로 끝나든 종료를 보고한다.
    struct Finish {
        Debugger* debugger;
        std::uint64_t task;
        ~Finish() {
            if (debugger) debugger->task_finished(task);
        }
    };
    if (debugger_) {
        task_ = debugger_->task_started();
    }
    const Finish finish{debugger_, task_};
    push_frame(module_, function_index, none, std::move(local_image));
    Frame& root = frames_.back();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::run: task arity mismatch for `" + root.function->name + "`");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    run_frames(0);
    return std::move(final_result_);
}

coop::Routine<int> run_mir_task(
    MirTaskSession* session,
    const Module* origin,
    Index function_index,
    std::vector<Value> arguments,
    std::shared_ptr<const CodeRevision> local_image,
    std::shared_ptr<const CodeRevision> job_image,
    std::shared_ptr<int> lease,
    bool is_job,
    bool is_entry) {
    (void)lease;
    Machine machine(*origin, session->out, session->audit, session->hits,
                    session->debugger, session->before_input, std::move(job_image), session);
    machine.set_mask_output(session->mask_output);
    struct TaskGuard {
        Machine& machine;
        bool started_debug = false;
        ~TaskGuard() {
            machine.finish_task_scopes();
            if (started_debug) machine.finish_debug_task();
        }
    } guard{machine, false};
    if (session->debugger) {
        machine.start_debug_task([&] {
            guard.started_debug = true;
            if (session->module.tasks || session->debugger->live) {
                session->scheduler.observe_panics([&machine](const char* kind, Position pos) {
                    machine.debug_panic(kind, pos);
                });
            }
        });
    }
    machine.push_root_frame(*origin, function_index, std::move(local_image));
    Frame& root = machine.back_frame();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::run: task arity mismatch for `" + root.function->name + "`");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    co_await machine.run_frames_async(0);
    if (machine.cancellation()) throw coop::Cancelled{machine.cancellation()};
    Value value = std::move(machine.final_result_ref());
    if (is_entry) {
        if (session->module.result_main) {
            const auto tag = std::get<std::int32_t>(std::get<ObjectHandle>(value)->children.front());
            machine.drop_entry_value(std::move(value));
            machine.drain_session_channels();
            co_return tag;
        }
        const int code = session->module.entry_kind() == EntryKind::I32 ? std::get<std::int32_t>(value) : 0;
        machine.drain_session_channels();
        co_return code;
    }
    co_return is_job ? std::get<std::int32_t>(value) : 0;
}

coop::Routine<int> Machine::run_frames_async(std::size_t base) {
    try {
        while (frames_.size() > base) {
            if (!hits_ && !debugger_) {
                if (run_fast(base, true)) break;
                if (frames_.size() <= base) break;
            }
            Frame& frame = frames_.back();
            const auto& code = frame.function->code;
            if (frame.pc >= code.size()) {
                throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
            }
            const Instruction& inst = code[frame.pc];
            if (debugger_) frame.debug_pc = frame.pc;
            const Index pc = frame.pc;
            const Index next = pc + 1;

            switch (inst.op) {
            case Op::Send: {
                const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
                Value payload = operand(frame, inst, 1);
                auto boxed = std::make_shared<Value>(std::move(payload));
                try {
                    co_await session_->scheduler.send_payload(session_->channels.at(channel), {0, boxed}, inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    drop_value(std::move(*boxed));
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Receive: {
                const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    auto raw = co_await session_->scheduler.receive_payload(
                        session_->channels.at(channel), inst.pos);
                    store(frames_.back(), dst, std::move(*std::static_pointer_cast<Value>(raw.boxed)));
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::ScopeJoin: {
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                try {
                    co_await session_->scheduler.join(session_->groups.at(scope), inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::ScopeClose: {
                const std::int32_t id = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                const Position pos = inst.pos;
                if (opened_scopes_.empty() || opened_scopes_.back() != id) {
                    throw std::logic_error("invalid scope close order");
                }
                auto group = session_->groups.at(id);
                session_->scheduler.leave_scope(group);
                opened_scopes_.pop_back();
                session_->groups.erase(id);
                bool completed = false;
                if (!cancellation_ || cancellation_ == group) {
                    cancellation_.reset();
                    try {
                        if (group->expired) co_await session_->scheduler.join(group, pos);
                        completed = !group->expired;
                    } catch (const coop::Cancelled& cancel) {
                        cancellation_ = cancel.group;
                    }
                }
                store(frames_.back(), dst, completed);
                frames_.back().pc = next;
                break;
            }
            case Op::NextJob: {
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    const std::int32_t val = co_await session_->scheduler.next_job(
                        session_->groups.at(scope), inst.pos);
                    store(frames_.back(), dst, val);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::SleepUntil: {
                const std::int32_t tick = as<std::int32_t>(arg(frame, inst, 0));
                try {
                    co_await session_->scheduler.sleep_until(tick, inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::AtomicLoad: {
                const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    const std::int32_t val = co_await session_->scheduler.load(
                        session_->atomics.at(cell), inst.pos, in_destructor_ > 0);
                    store(frames_.back(), dst, val);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::AtomicStore: {
                const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
                const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
                const Position pos = inst.pos;
                const Instruction* inst_ptr = &inst;
                std::optional<std::int32_t> previous;
                try {
                    co_await session_->scheduler.store(
                        session_->atomics.at(cell), value, pos, in_destructor_ > 0,
                        debugger_ ? &previous : nullptr);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                if (previous && *previous != value) {
                    Frame& cur = frames_.back();
                    const DebugSite at{task_, cur.debug_id, frames_.size(), pos, false, inst_ptr, cur.revision,
                                       debugger_->stop_started()};
                    debugger_->data_change(at, cell, *previous, value, [this, pos] { return debug_stack(pos); });
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Spawn:
            case Op::SpawnJob: {
                if (inst.args.empty()) throw std::logic_error("mir::run: spawn lacks a scope operand");
                if (inst.target >= frame.image->functions.size()) {
                    throw std::logic_error("mir::run: spawn target out of range");
                }
                const Function& callee = frame.image->functions[inst.target];
                const bool job = inst.op == Op::SpawnJob;
                if (inst.args.size() != 1 + callee.parameters + job || callee.parameters > callee.slots.size()) {
                    throw std::logic_error("mir::run: spawn arity mismatch for `" + callee.name + "`");
                }
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                std::vector<Value> captured;
                captured.reserve(callee.parameters);
                for (std::size_t i = 1; i <= callee.parameters; ++i) {
                    captured.push_back(operand(frame, inst, i));
                }
                auto lease = debugger_ && debugger_->live
                    ? debugger_->live->retain_async(callee.pos.file, callee.name)
                    : nullptr;
                const Position pos = inst.pos;
                if (job) {
                    const auto priority = as<std::int32_t>(arg(frame, inst, inst.args.size() - 1));
                    if (session_->options.job_workers != 0) {
                        const Module& child_mod = *frame.image;
                        std::function<int()> kernel = [&child_mod, out = &out_, audit = &audit_, hits = hits_,
                                                       dbg = debugger_, bi = before_input_, target = inst.target,
                                                       retained = frame.retained, lease = std::move(lease),
                                                       mask = mask_output_,
                                                       arguments = std::move(captured)]() mutable -> int {
                            (void)lease;
                            Machine child(child_mod, *out, *audit, hits, dbg, bi, retained, nullptr);
                            child.set_mask_output(mask);
                            Value result = child.run_task(target, std::move(arguments), nullptr);
                            return std::get<std::int32_t>(result);
                        };
                        try {
                            co_await session_->scheduler.spawn_job(
                                session_->groups.at(scope), {}, pos, static_cast<JobPriority>(priority),
                                0, std::move(kernel), false);
                        } catch (const coop::Cancelled& cancel) {
                            cancellation_ = cancel.group;
                        }
                    } else {
                        auto child = run_mir_task(
                            session_, frame.image, inst.target, std::move(captured),
                            inst.local_closure_call ? frame.retained : nullptr, frame.retained,
                            std::move(lease), true, false);
                        try {
                            co_await session_->scheduler.spawn_job(
                                session_->groups.at(scope), std::move(child), pos,
                                static_cast<JobPriority>(priority), 0, {}, false);
                        } catch (const coop::Cancelled& cancel) {
                            cancellation_ = cancel.group;
                        }
                    }
                } else {
                    auto child = run_mir_task(
                        session_, frame.image, inst.target, std::move(captured),
                        inst.local_closure_call ? frame.retained : nullptr, nullptr,
                        std::move(lease), false, false);
                    try {
                        co_await session_->scheduler.spawn(session_->groups.at(scope), std::move(child), pos);
                    } catch (const coop::Cancelled& cancel) {
                        cancellation_ = cancel.group;
                    }
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Supervise: {
                const std::int32_t max_restarts = as<std::int32_t>(arg(frame, inst, 0));
                const std::int32_t within_ticks = as<std::int32_t>(arg(frame, inst, 1));
                if (max_restarts < 0) fail("supervisor", inst.pos, "supervisor max_restarts must be non-negative");
                if (within_ticks < 0) fail("supervisor", inst.pos, "supervisor within_ticks must be non-negative");
                if (inst.target >= frame.image->functions.size() ||
                    inst.secondary_target >= frame.image->functions.size()) {
                    throw std::logic_error("mir::run: supervise target out of range");
                }
                const Module& origin = *frame.image;
                const Index child_idx = inst.target;
                const Index fail_idx = inst.secondary_target;
                const Index dst = inst.dst;
                std::vector<Value> child_args;
                for (std::size_t i = 2; i < inst.args.size(); ++i) child_args.push_back(operand(frame, inst, i));
                struct SuperviseArgsGuard {
                    Machine& vm;
                    std::vector<Value>& args;
                    ~SuperviseArgsGuard() {
                        for (Value& v : args) vm.drop_value(std::move(v));
                    }
                } sup_guard{*this, child_args};
                const auto clone_args = [&]() {
                    std::vector<Value> out;
                    out.reserve(child_args.size());
                    for (const Value& v : child_args) {
                        if (const auto* obj = std::get_if<ObjectHandle>(&v); obj && *obj && (*obj)->arc) {
                            auto copy = std::make_shared<Object>();
                            copy->origin = (*obj)->origin;
                            copy->retained = (*obj)->retained;
                            copy->type = (*obj)->type;
                            copy->created = (*obj)->created;
                            copy->arc = (*obj)->arc;
                            copy->arc->retain();
                            out.push_back(std::move(copy));
                        } else {
                            out.push_back(v);
                        }
                    }
                    return out;
                };

                std::deque<std::int32_t> failures;
                std::int32_t attempt = 0;
                bool succeeded = false;
                const std::size_t child_base = frames_.size();
                const std::size_t saved_scopes = opened_scopes_.size();
                while (true) {
                    ++attempt;
                    bool failed = false;
                    auto prev_notifier = std::move(panic_notifier_);
                    panic_notifier_ = [this, &origin, fail_idx, attempt]() {
                        const std::size_t notify_base = frames_.size();
                        push_frame(origin, fail_idx, none);
                        frames_.back().slots[0] = Value{attempt};
                        run_frames(notify_base);
                    };
                    try {
                        auto attempt_args = clone_args();
                        push_frame(origin, child_idx, none);
                        for (std::size_t i = 0; i < attempt_args.size(); ++i)
                            frames_.back().slots[i] = std::move(attempt_args[i]);
                        co_await run_frames_async(child_base);
                        succeeded = true;
                    } catch (const Diagnostic&) {
                        unwind_scopes_to(saved_scopes);
                        if (session_->scheduler.is_aborting()) {
                            panic_notifier_ = std::move(prev_notifier);
                            throw;
                        }
                        failed = true;
                    }
                    panic_notifier_ = std::move(prev_notifier);
                    if (!failed) break;
                    const std::int32_t now = session_->scheduler.now();
                    failures.push_back(now);
                    while (!failures.empty() && (now - failures.front()) > within_ticks) failures.pop_front();
                    if (max_restarts == 0 || static_cast<std::int32_t>(failures.size()) > max_restarts) {
                        succeeded = false;
                        break;
                    }
                }
                store(frames_.back(), dst, succeeded);
                frames_.back().pc = next;
                break;
            }
            case Op::LiveIo: {
                const auto op = static_cast<live_io::Op>(inst.integer);
                if (live_io::is_async_socket_op(op) && in_destructor_ == 0) {
                    live_io::Scalars scalars{};
                    live_io::Resources resources{};
                    std::string text;
                    std::string extra;
                    bool has_text = false;
                    for (std::size_t i = 0; i < inst.args.size(); ++i) {
                        const Value& val = arg(frame, inst, i);
                        if (const auto* scalar = std::get_if<std::int32_t>(&val)) scalars[i] = *scalar;
                        else if (const auto* object = std::get_if<ObjectHandle>(&val)) {
                            resources[i] = (*object)->resource.get();
                        } else {
                            if (!has_text) { text = as<std::string>(val); has_text = true; }
                            else extra = as<std::string>(val);
                        }
                    }
                    out_.flush();
                    const Position pos = inst.pos;
                    const Instruction* inst_ptr = &inst;
                    try {
                        auto result = co_await session_->scheduler.live_io_call(
                            op, scalars, resources, std::move(text), std::move(extra));
                        store_live_io_result(frames_.back(), *inst_ptr, std::move(result));
                    } catch (const live_io::Error& error) {
                        fail("binary_io", pos, error.what());
                    } catch (const std::bad_alloc&) {
                        fail("binary_io", pos, "binary I/O allocation failed");
                    }
                    frames_.back().pc = next;
                    break;
                }
                step();
                break;
            }
            default:
                step();
                break;
            }
        }
    } catch (const Diagnostic& d) {
        if (unwinding_ > 0) {
            halt(d);
        }
        unwind_frames(base);
        throw;
    }
    co_return 0;
}


} // namespace salus::mir::vm_detail
