// Makes clang's __ptr32 __uptr (addrspace 271) IR selectable on x86-64 and
// checks every narrowing of a host pointer; game memory is below 4 GB, so no base.
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"

using namespace llvm;

namespace {

constexpr unsigned kPtr32 = 271;

bool isPtr32(Type *type) {
    return type->isPointerTy() && type->getPointerAddressSpace() == kPtr32;
}

bool isNativePtr(Type *type) {
    return type->isPointerTy() && type->getPointerAddressSpace() == 0;
}

// AsmPrinter cannot emit an addrspacecast in an initializer; a ptrtoint to i32
// it can, as a 32-bit relocation the linker checks.
Constant *lowerInitializer(Constant *value) {
    if (isa<GlobalValue>(value) || isa<ConstantData>(value))
        return value;
    Type *i32 = Type::getInt32Ty(value->getContext());
    SmallVector<Constant *, 16> operands;
    bool changed = false;
    for (Use &use : value->operands()) {
        Constant *operand = lowerInitializer(cast<Constant>(use.get()));
        changed |= operand != use.get();
        operands.push_back(operand);
    }
    if (auto *expr = dyn_cast<ConstantExpr>(value)) {
        // Both address spaces hold null as 0 on x86.
        if (expr->getOpcode() == Instruction::AddrSpaceCast && isa<ConstantPointerNull>(operands[0]))
            return ConstantPointerNull::get(cast<PointerType>(expr->getType()));
        if (expr->getOpcode() == Instruction::AddrSpaceCast && isPtr32(expr->getType()) &&
            isNativePtr(operands[0]->getType()))
            return ConstantExpr::getIntToPtr(ConstantExpr::getPtrToInt(operands[0], i32), expr->getType());
        return changed ? expr->getWithOperands(operands) : value;
    }
    if (!changed)
        return value;
    if (auto *type = dyn_cast<StructType>(value->getType()))
        return ConstantStruct::get(type, operands);
    if (auto *type = dyn_cast<ArrayType>(value->getType()))
        return ConstantArray::get(type, operands);
    if (isa<ConstantVector>(value))
        return ConstantVector::get(operands);
    return value;
}

bool hasAddrSpaceCast(Constant *value) {
    if (auto *expr = dyn_cast<ConstantExpr>(value); expr && expr->getOpcode() == Instruction::AddrSpaceCast)
        return true;
    if (isa<GlobalValue>(value) || isa<ConstantData>(value))
        return false;
    for (Use &use : value->operands())
        if (hasAddrSpaceCast(cast<Constant>(use.get())))
            return true;
    return false;
}

Constant *repairConstant(Constant *value) {
    if (isa<GlobalValue>(value) || isa<ConstantData>(value))
        return value;
    SmallVector<Constant *, 16> operands;
    bool changed = false;
    for (Use &use : value->operands()) {
        Constant *operand = repairConstant(cast<Constant>(use.get()));
        changed |= operand != use.get();
        operands.push_back(operand);
    }
    if (auto *expr = dyn_cast<ConstantExpr>(value)) {
        if (expr->getOpcode() == Instruction::BitCast && expr->getType()->isPointerTy() &&
            operands[0]->getType()->isPointerTy() && expr->getType() != operands[0]->getType())
            return ConstantExpr::getAddrSpaceCast(operands[0], expr->getType());
        return changed ? expr->getWithOperands(operands) : value;
    }
    if (!changed)
        return value;
    if (auto *type = dyn_cast<StructType>(value->getType()))
        return ConstantStruct::get(type, operands);
    if (auto *type = dyn_cast<ArrayType>(value->getType()))
        return ConstantArray::get(type, operands);
    if (isa<ConstantVector>(value))
        return ConstantVector::get(operands);
    return value;
}

// Caps the alignment of every access through `pointer` or a pointer derived from it.
static bool capAccessAlign(Value *pointer, Align cap, SmallPtrSetImpl<Value *> &seen) {
    if (!seen.insert(pointer).second)
        return false;
    bool changed = false;
    for (User *user : pointer->users()) {
        if (isa<GEPOperator>(user) || isa<BitCastOperator>(user) || isa<AddrSpaceCastOperator>(user) ||
            isa<PHINode>(user) || isa<SelectInst>(user)) {
            changed |= capAccessAlign(user, cap, seen);
        }
        else if (auto *load = dyn_cast<LoadInst>(user)) {
            if (load->getAlign() > cap) {
                load->setAlignment(cap);
                changed = true;
            }
        }
        else if (auto *store = dyn_cast<StoreInst>(user)) {
            if (store->getPointerOperand() == pointer && store->getAlign() > cap) {
                store->setAlignment(cap);
                changed = true;
            }
        }
        else if (auto *rmw = dyn_cast<AtomicRMWInst>(user)) {
            if (rmw->getAlign() > cap) {
                rmw->setAlignment(cap);
                changed = true;
            }
        }
        else if (auto *xchg = dyn_cast<AtomicCmpXchgInst>(user)) {
            if (xchg->getPointerOperand() == pointer && xchg->getAlign() > cap) {
                xchg->setAlignment(cap);
                changed = true;
            }
        }
        else if (auto *call = dyn_cast<CallBase>(user)) {
            for (unsigned i = 0; i < call->arg_size(); i++) {
                if (call->getArgOperand(i) != pointer)
                    continue;
                MaybeAlign current = call->getParamAlign(i);
                if (current && *current > cap) {
                    call->removeParamAttr(i, Attribute::Alignment);
                    call->addParamAttr(i, Attribute::getWithAlignment(call->getContext(), cap));
                    changed = true;
                }
            }
        }
    }
    return changed;
}

// Marks [offset, offset + size of each scalar in type) in `data`, for an object of at most 16 bytes.
static void markData(Type *type, uint64_t offset, const DataLayout &layout, uint32_t &data) {
    if (auto *record = dyn_cast<StructType>(type)) {
        const StructLayout *fields = layout.getStructLayout(record);
        for (unsigned i = 0; i < record->getNumElements(); ++i)
            markData(record->getElementType(i), offset + fields->getElementOffset(i), layout, data);
    }
    else if (auto *array = dyn_cast<ArrayType>(type)) {
        uint64_t step = layout.getTypeAllocSize(array->getElementType());
        for (uint64_t i = 0; i < array->getNumElements(); ++i)
            markData(array->getElementType(), offset + i * step, layout, data);
    }
    else {
        uint64_t end = offset + layout.getTypeStoreSize(type);
        for (uint64_t byte = offset; byte < end && byte < 32; ++byte)
            data |= 1u << byte;
    }
}

// Clang's x86-64 classification types an eightbyte that starts with a 32-bit pointer as
// that pointer alone, so a struct passed or returned in registers drops the bytes after it.
// A struct of 8 bytes or less is coerced to the bare pointer, which this cannot see.
static void refuseLossyCoercion(Instruction &inst, const DataLayout &layout) {
    Type *view = nullptr;
    Value *base = nullptr;
    if (auto *gep = dyn_cast<GetElementPtrInst>(&inst)) {
        view = gep->getSourceElementType();
        base = gep->getPointerOperand();
    }
    else if (auto *load = dyn_cast<LoadInst>(&inst)) {
        view = load->getType();
        base = load->getPointerOperand();
    }
    else if (auto *store = dyn_cast<StoreInst>(&inst)) {
        view = store->getValueOperand()->getType();
        base = store->getPointerOperand();
    }
    auto *coerced = dyn_cast_or_null<StructType>(view);
    if (!coerced || !coerced->isLiteral() || none_of(coerced->elements(), isPtr32))
        return;
    auto *object = dyn_cast<AllocaInst>(getUnderlyingObject(base));
    if (!object || object->getAllocatedType() == coerced ||
        layout.getTypeAllocSize(object->getAllocatedType()) > 16)
        return;
    uint32_t held = 0, passed = 0;
    markData(object->getAllocatedType(), 0, layout, held);
    markData(coerced, 0, layout, passed);
    uint32_t lost = held & ~passed;
    if (!lost)
        return;
    std::string site = inst.getFunction()->getName().str();
    if (const DebugLoc &loc = inst.getDebugLoc())
        site += ":" + std::to_string(loc.getLine());
    report_fatal_error(Twine("ptr32: a struct passed or returned by value with a 32-bit pointer loses bytes from ") +
                       Twine(countr_zero(lost)) + " in " + site + "; pass it through a pointer");
}

// A struct of 8 bytes or less that starts with a 32-bit pointer is coerced to that pointer alone,
// so bytes 4 to 7 are lost. Clang gives it no noundef, which a pointer parameter always has and a
// result has only in C++ (a mangled name), so C results go unchecked. `address` is where
// the coerced value is loaded from or stored to: the struct, or its first field.
static void refuseShortCoercion(Value *address, Instruction &inst, const DataLayout &layout) {
    Type *view = nullptr;
    if (auto *gep = dyn_cast<GEPOperator>(address))
        view = gep->hasAllZeroIndices() ? gep->getSourceElementType() : nullptr;
    else if (auto *object = dyn_cast<AllocaInst>(address))
        view = object->getAllocatedType();
    else if (auto *global = dyn_cast<GlobalVariable>(address))
        view = global->getValueType();
    auto *record = dyn_cast_or_null<StructType>(view);
    if (view && !record)
        return;
    uint32_t data = 0;
    if (record && layout.getTypeAllocSize(record) <= 16)
        markData(record, 0, layout, data);
    if (record && !(data & 0xf0))
        return;
    std::string site = inst.getFunction()->getName().str();
    if (const DebugLoc &loc = inst.getDebugLoc())
        site += ":" + std::to_string(loc.getLine());
    report_fatal_error(Twine("ptr32: a struct passed or returned by value with a 32-bit pointer ") +
                       (record ? "loses bytes from 4" : "is coerced from a struct this cannot see") + " in " +
                       site + "; pass it through a pointer");
}

static bool isCoercedPtr32(Type *type, bool noundef) {
    return !noundef && isPtr32(type);
}

static void refuseShortCoercions(Function &function, const DataLayout &layout) {
    for (Argument &arg : function.args()) {
        if (!isCoercedPtr32(arg.getType(), arg.hasAttribute(Attribute::NoUndef)))
            continue;
        for (User *user : arg.users())
            if (auto *store = dyn_cast<StoreInst>(user); store && store->getValueOperand() == &arg)
                refuseShortCoercion(store->getPointerOperand(), *store, layout);
    }
    bool coercedResult = function.getName().starts_with("_Z") &&
                         isCoercedPtr32(function.getReturnType(), function.getAttributes().hasRetAttr(Attribute::NoUndef));
    for (Instruction &inst : instructions(function)) {
        if (auto *ret = dyn_cast<ReturnInst>(&inst); ret && coercedResult) {
            if (auto *load = dyn_cast_or_null<LoadInst>(ret->getReturnValue()))
                refuseShortCoercion(load->getPointerOperand(), *ret, layout);
            continue;
        }
        auto *call = dyn_cast<CallBase>(&inst);
        if (!call || isa<IntrinsicInst>(call))
            continue;
        for (unsigned i = 0; i < call->arg_size(); i++) {
            if (!isCoercedPtr32(call->getArgOperand(i)->getType(), call->paramHasAttr(i, Attribute::NoUndef)))
                continue;
            if (auto *load = dyn_cast<LoadInst>(call->getArgOperand(i)))
                refuseShortCoercion(load->getPointerOperand(), *call, layout);
        }
        Function *callee = call->getCalledFunction();
        if (!callee || !callee->getName().starts_with("_Z") ||
            !isCoercedPtr32(call->getType(), call->hasRetAttr(Attribute::NoUndef)))
            continue;
        for (User *user : call->users())
            if (auto *store = dyn_cast<StoreInst>(user); store && store->getValueOperand() == call)
                refuseShortCoercion(store->getPointerOperand(), *store, layout);
    }
}

// Clang joins a host pointer and a 32-bit one with a bitcast, or with a phi or
// select of mixed types; each is an addrspacecast.
struct Ptr32Repair : PassInfoMixin<Ptr32Repair>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        bool changed = false;
        // x86-64 assumes a 16-byte aligned array of 16 bytes or more, but an extern array
        // may be original data at its MIPS alignment; movaps on it faults.
        const DataLayout &layout = module.getDataLayout();
        for (GlobalVariable &global : module.globals()) {
            auto *array = dyn_cast<ArrayType>(global.getValueType());
            if (!global.isDeclaration() || !array)
                continue;
            Type *element = array->getElementType();
            while (auto *inner = dyn_cast<ArrayType>(element))
                element = inner->getElementType();
            Align natural = layout.getABITypeAlign(element);
            if (global.getAlign() && *global.getAlign() > natural) {
                global.setAlignment(natural);
                changed = true;
            }
            SmallPtrSet<Value *, 16> seen;
            changed |= capAccessAlign(&global, natural, seen);
        }
        for (GlobalVariable &global : module.globals()) {
            if (!global.hasInitializer())
                continue;
            Constant *init = repairConstant(global.getInitializer());
            if (init == global.getInitializer())
                continue;
            global.setInitializer(init);
            changed = true;
        }
        for (Function &function : module) {
            SmallVector<Instruction *, 32> work;
            for (Instruction &inst : instructions(function))
                work.push_back(&inst);
            refuseShortCoercions(function, layout);
            for (Instruction *inst : work) {
                refuseLossyCoercion(*inst, layout);
                for (Use &use : inst->operands()) {
                    auto *constant = dyn_cast<ConstantExpr>(use.get());
                    if (!constant)
                        continue;
                    Constant *fixed = repairConstant(constant);
                    if (fixed == constant)
                        continue;
                    use.set(fixed);
                    changed = true;
                }
                if (auto *cast = dyn_cast<BitCastInst>(inst)) {
                    if (!cast->getSrcTy()->isPointerTy() || !cast->getDestTy()->isPointerTy() ||
                        cast->getSrcTy() == cast->getDestTy())
                        continue;
                    auto *fixed = new AddrSpaceCastInst(cast->getOperand(0), cast->getDestTy(), "", cast->getIterator());
                    fixed->setDebugLoc(cast->getDebugLoc());
                    cast->replaceAllUsesWith(fixed);
                    cast->eraseFromParent();
                    changed = true;
                }
                else if (auto *phi = dyn_cast<PHINode>(inst)) {
                    for (unsigned i = 0; i < phi->getNumIncomingValues(); ++i) {
                        Value *in = phi->getIncomingValue(i);
                        if (in->getType() == phi->getType() || !in->getType()->isPointerTy())
                            continue;
                        IRBuilder<> builder(phi->getIncomingBlock(i)->getTerminator());
                        phi->setIncomingValue(i, builder.CreateAddrSpaceCast(in, phi->getType()));
                        changed = true;
                    }
                }
                else if (auto *select = dyn_cast<SelectInst>(inst)) {
                    for (unsigned i = 1; i < 3; ++i) {
                        Value *in = select->getOperand(i);
                        if (in->getType() == select->getType() || !in->getType()->isPointerTy())
                            continue;
                        IRBuilder<> builder(select);
                        select->setOperand(i, builder.CreateAddrSpaceCast(in, select->getType()));
                        changed = true;
                    }
                }
                else if (auto *store = dyn_cast<StoreInst>(inst)) {
                    // A reference bound to obj->*member of a 32-bit obj gets the
                    // member's 32-bit address stored into its 64-bit slot.
                    auto *slot = dyn_cast<AllocaInst>(store->getPointerOperand());
                    Value *value = store->getValueOperand();
                    if (!slot || !slot->getAllocatedType()->isPointerTy() || !value->getType()->isPointerTy() ||
                        value->getType() == slot->getAllocatedType())
                        continue;
                    IRBuilder<> builder(store);
                    store->setOperand(0, builder.CreateAddrSpaceCast(value, slot->getAllocatedType()));
                    changed = true;
                }
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// The backend lowers memory intrinsics only in address space 0.
bool lowerMemIntrinsic(MemIntrinsic *mem, Type *nativePtr) {
    auto *transfer = dyn_cast<MemTransferInst>(mem);
    bool dest = isPtr32(mem->getRawDest()->getType());
    bool source = transfer && isPtr32(transfer->getRawSource()->getType());
    if (!dest && !source)
        return false;
    IRBuilder<> builder(mem);
    Value *destPtr = builder.CreateAddrSpaceCast(mem->getRawDest(), nativePtr);
    CallInst *lowered;
    if (auto *set = dyn_cast<MemSetInst>(mem)) {
        lowered =
            builder.CreateMemSet(destPtr, set->getValue(), set->getLength(), set->getDestAlign(), set->isVolatile());
    }
    else if (transfer) {
        Value *sourcePtr = builder.CreateAddrSpaceCast(transfer->getRawSource(), nativePtr);
        lowered = isa<MemMoveInst>(mem)
                      ? builder.CreateMemMove(destPtr, transfer->getDestAlign(), sourcePtr, transfer->getSourceAlign(),
                                              transfer->getLength(), transfer->isVolatile())
                      : builder.CreateMemCpy(destPtr, transfer->getDestAlign(), sourcePtr, transfer->getSourceAlign(),
                                             transfer->getLength(), transfer->isVolatile());
    }
    else {
        return false;
    }
    lowered->setDebugLoc(mem->getDebugLoc());
    mem->eraseFromParent();
    return true;
}

// A game function reaching native code gets a thunk
// that narrows pointer arguments with a check; a native one in a game pointer, one that widens.
bool hasPointer(FunctionType *type, unsigned space) {
    auto match = [&](Type *t) { return t->isPointerTy() && t->getPointerAddressSpace() == space; };
    if (match(type->getReturnType()))
        return true;
    for (Type *param : type->params())
        if (match(param))
            return true;
    return false;
}

Function *makeThunk(Function &target, unsigned from, unsigned to, const char *suffix) {
    Module &module = *target.getParent();
    std::string name = (target.getName() + suffix).str();
    if (Function *existing = module.getFunction(name))
        return existing;
    FunctionType *type = target.getFunctionType();
    if (type->isVarArg())
        report_fatal_error(Twine("ptr32: variadic function ") + target.getName() +
                           " crosses between game and native code");
    LLVMContext &context = module.getContext();
    auto swap = [&](Type *t) -> Type * {
        return t->isPointerTy() && t->getPointerAddressSpace() == from ? PointerType::get(context, to) : t;
    };
    SmallVector<Type *, 8> params;
    for (Type *param : type->params())
        params.push_back(swap(param));
    FunctionType *thunkType = FunctionType::get(swap(type->getReturnType()), params, false);
    Function *thunk = Function::Create(thunkType, GlobalValue::InternalLinkage, name, module);
    IRBuilder<> builder(BasicBlock::Create(context, "", thunk));
    SmallVector<Value *, 8> args;
    for (unsigned i = 0; i < type->getNumParams(); ++i) {
        Value *arg = thunk->getArg(i);
        args.push_back(
            arg->getType() == type->getParamType(i) ? arg : builder.CreateAddrSpaceCast(arg, type->getParamType(i)));
    }
    CallInst *call = builder.CreateCall(type, &target, args);
    call->setCallingConv(target.getCallingConv());
    call->setIsNoInline();
    if (type->getReturnType()->isVoidTy())
        builder.CreateRetVoid();
    else if (type->getReturnType() == thunkType->getReturnType())
        builder.CreateRet(call);
    else
        builder.CreateRet(builder.CreateAddrSpaceCast(call, thunkType->getReturnType()));
    return thunk;
}

enum : unsigned { kToNative = 1, kCalled = 2, kToGame = 4 };

// Where a select or phi of functions goes. Clang emits one for `c ? (fn_t)f : (fn_t)g`,
// whose casts each name a function, so the marker passes it and only this sees it.
unsigned reach(Value *value, FunctionType *type, SmallPtrSetImpl<Value *> &seen) {
    if (!seen.insert(value).second)
        return 0;
    unsigned where = 0;
    for (Use &use : value->uses()) {
        User *user = use.getUser();
        if ((isa<SelectInst>(user) && use.getOperandNo() != 0) || isa<PHINode>(user))
            where |= reach(user, type, seen);
        else if (auto *call = dyn_cast<CallBase>(user)) {
            // A call through the other side's type wants the thunk, as a conversion does.
            if (!call->isCallee(&use))
                where |= kToNative;
            else if (call->getFunctionType() == type)
                where |= kCalled;
            else
                where |= hasPointer(call->getFunctionType(), kPtr32) ? kToGame : kToNative;
        }
        else if (auto *store = dyn_cast<StoreInst>(user))
            where |= store->getValueOperand() == value ? kToNative : 0;
        else if (isa<ReturnInst>(user))
            where |= isNativePtr(value->getType()) ? kToNative : 0;
        else if (auto *cast = dyn_cast<AddrSpaceCastInst>(user))
            where |= isPtr32(cast->getDestTy()) ? kToGame : 0;
    }
    return where;
}

// A constant user is replaced whole, once, so it is not visited through a second use.
bool replaceUses(Function &function, ArrayRef<Use *> uses, unsigned from, unsigned to, const char *suffix) {
    if (uses.empty())
        return false;
    Function *thunk = makeThunk(function, from, to, suffix);
    SmallPtrSet<Constant *, 4> constants;
    for (Use *use : uses) {
        if (auto *constant = dyn_cast<Constant>(use->getUser()))
            constants.insert(constant);
        else
            use->set(thunk);
    }
    for (Constant *constant : constants)
        constant->handleOperandChange(&function, thunk);
    return true;
}

struct Ptr32Thunk : PassInfoMixin<Ptr32Thunk>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        bool changed = false;
        SmallVector<Function *, 64> functions;
        for (Function &function : module)
            if (!function.isIntrinsic() && !function.getName().ends_with(".ptr32"))
                functions.push_back(&function);
        for (Function *function : functions) {
            FunctionType *type = function->getFunctionType();
            bool game = hasPointer(type, kPtr32);
            bool native = hasPointer(type, 0);
            if (!game && !native)
                continue;
            SmallVector<Use *, 8> toNative, toGame;
            for (Use &use : function->uses()) {
                User *user = use.getUser();
                if (auto *call = dyn_cast<CallBase>(user)) {
                    if (game && !call->isCallee(&use))
                        toNative.push_back(&use);
                }
                else if (auto *store = dyn_cast<StoreInst>(user)) {
                    if (game && store->getValueOperand() == function)
                        toNative.push_back(&use);
                }
                else if (isa<ReturnInst>(user)) {
                    if (game && isNativePtr(user->getOperand(0)->getType()))
                        toNative.push_back(&use);
                }
                else if (isa<ConstantStruct>(user) || isa<ConstantArray>(user)) {
                    if (game)
                        toNative.push_back(&use);
                }
                else if (auto *cast = dyn_cast<AddrSpaceCastInst>(user)) {
                    if (native && isPtr32(cast->getDestTy()))
                        toGame.push_back(&use);
                }
                else if (auto *expr = dyn_cast<ConstantExpr>(user)) {
                    if (native && expr->getOpcode() == Instruction::AddrSpaceCast && isPtr32(expr->getType()))
                        toGame.push_back(&use);
                }
                else if ((isa<SelectInst>(user) && use.getOperandNo() != 0) || isa<PHINode>(user)) {
                    SmallPtrSet<Value *, 8> seen;
                    unsigned where = reach(user, type, seen);
                    bool toN = game && (where & kToNative), toG = native && (where & kToGame);
                    // One operand cannot be both the thunk and the function.
                    if ((toN || toG) && ((where & kCalled) || (toN && toG)))
                        report_fatal_error(Twine("ptr32: ") + function->getName() + " in a select or phi in " +
                                           llvm::cast<Instruction>(user)->getFunction()->getName() +
                                           " is both called and converted across game and native code");
                    if (toN)
                        toNative.push_back(&use);
                    if (toG)
                        toGame.push_back(&use);
                }
            }
            changed |= replaceUses(*function, toNative, kPtr32, 0, ".native.ptr32");
            changed |= replaceUses(*function, toGame, 0, kPtr32, ".game.ptr32");
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// The check each narrowing gets, inlined: only a pointer that does not fit calls
// smtPtr32Narrow, which aborts naming the site.
static FunctionCallee getNarrowInline(Module &module, Type *nativePtr, Type *i32) {
    LLVMContext &context = module.getContext();
    FunctionType *type = FunctionType::get(i32, {nativePtr, nativePtr}, false);
    FunctionCallee fail = module.getOrInsertFunction("smtPtr32Narrow", type);
    Function *check = Function::Create(type, GlobalValue::InternalLinkage, "smtPtr32Narrow.inline", module);
    check->addFnAttr(Attribute::AlwaysInline);
    BasicBlock *entry = BasicBlock::Create(context, "entry", check);
    BasicBlock *low = BasicBlock::Create(context, "low", check);
    BasicBlock *high = BasicBlock::Create(context, "high", check);
    IRBuilder<> builder(entry);
    Value *bits = builder.CreatePtrToInt(check->getArg(0), builder.getInt64Ty());
    Value *fits = builder.CreateICmpULT(bits, builder.getInt64(1ull << 32));
    builder.CreateCondBr(fits, low, high, MDBuilder(context).createLikelyBranchWeights());
    builder.SetInsertPoint(low);
    // Opaque as the call was: an optimizer seeing through it gives original data the
    // pointee's alignment, and check_sse_align then finds movaps through a register.
    InlineAsm *opaque = InlineAsm::get(FunctionType::get(i32, {i32}, false), "", "=r,0", false);
    builder.CreateRet(builder.CreateCall(opaque, {builder.CreateTrunc(bits, i32)}));
    builder.SetInsertPoint(high);
    builder.CreateRet(builder.CreateCall(fail, {check->getArg(0), check->getArg(1)}));
    return FunctionCallee(type, check);
}

// Runs before the optimizer, so it sees every conversion the source makes.
struct Ptr32Check : PassInfoMixin<Ptr32Check>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        LLVMContext &context = module.getContext();
        Type *nativePtr = PointerType::get(context, 0);
        Type *i32 = Type::getInt32Ty(context);
        FunctionCallee narrow = getNarrowInline(module, nativePtr, i32);
        bool changed = false;

        auto siteName = [&](Instruction &inst) -> Constant * {
            std::string text = inst.getFunction()->getName().str();
            if (const DebugLoc &loc = inst.getDebugLoc())
                text += ":" + std::to_string(loc.getLine());
            IRBuilder<> builder(&inst);
            return builder.CreateGlobalString(text, "ptr32.site");
        };

        for (Function &function : module) {
            if (function.isDeclaration())
                continue;
            SmallVector<Instruction *, 32> work;
            for (Instruction &inst : instructions(function))
                work.push_back(&inst);
            for (Instruction *inst : work) {
                Value *source = nullptr;
                if (auto *cast = dyn_cast<AddrSpaceCastInst>(inst)) {
                    if (isNativePtr(cast->getSrcTy()) && isPtr32(cast->getDestTy()))
                        source = cast->getOperand(0);
                }
                else if (auto *cast = dyn_cast<PtrToIntInst>(inst)) {
                    if (isNativePtr(cast->getSrcTy()) && cast->getDestTy()->getIntegerBitWidth() <= 32)
                        source = cast->getOperand(0);
                }
                if (!source)
                    continue;
                IRBuilder<> builder(inst);
                Value *low = builder.CreateCall(narrow, {source, siteName(*inst)});
                inst->replaceAllUsesWith(inst->getType()->isPointerTy()
                                             ? builder.CreateIntToPtr(low, inst->getType())
                                             : builder.CreateZExtOrTrunc(low, inst->getType()));
                inst->eraseFromParent();
                changed = true;
            }
        }
        if (auto *helper = dyn_cast<Function>(narrow.getCallee()); helper && helper->use_empty())
            helper->eraseFromParent();
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// Vector addrspacecasts the vectorizer makes; x86 lowers neither direction.
// A narrowing left here joins constants, which the linker checks.
Value *lowerVectorCast(AddrSpaceCastInst *inst) {
    auto *destType = dyn_cast<VectorType>(inst->getDestTy());
    if (!destType)
        return nullptr;
    auto *srcType = cast<VectorType>(inst->getSrcTy());
    IRBuilder<> builder(inst);
    Type *srcInt =
        VectorType::get(builder.getIntNTy(srcType->getElementType()->getPointerAddressSpace() == kPtr32 ? 32 : 64),
                        srcType->getElementCount());
    Type *destInt =
        VectorType::get(builder.getIntNTy(destType->getElementType()->getPointerAddressSpace() == kPtr32 ? 32 : 64),
                        destType->getElementCount());
    Value *bits = builder.CreatePtrToInt(inst->getOperand(0), srcInt);
    return builder.CreateIntToPtr(builder.CreateZExtOrTrunc(bits, destInt), destType);
}

// CodeGenPrepare raises a memory intrinsic's alignment to what known bits prove, and
// LLVM 22 on lowers each side at its own, so a global's alignment reaches movaps through
// an index register. An opaque copy of the pointer hides it; a constant offset from a
// global or a stack slot stays visible.
// A variable length is a library call, which no alignment reaches. CodeGenPrepare reads
// the pointer under its casts, which known bits do not cross for a widening addrspacecast.
static bool hideKnownAlign(MemIntrinsic *mem, unsigned index, Align cap, const DataLayout &layout) {
    Value *pointer = mem->getArgOperand(index);
    APInt offset(layout.getIndexTypeSizeInBits(pointer->getType()), 0);
    Value *base = pointer->stripAndAccumulateConstantOffsets(layout, offset, true);
    if (!isa<ConstantInt>(mem->getLength()) || isa<AllocaInst>(base) || isa<GlobalValue>(base) ||
        computeKnownBits(pointer->stripPointerCasts(), layout).countMinTrailingZeros() <= Log2(cap))
        return false;
    IRBuilder<> builder(mem);
    Type *type = pointer->getType();
    InlineAsm *opaque = InlineAsm::get(FunctionType::get(type, {type}, false), "", "=r,0", false);
    mem->setArgOperand(index, builder.CreateCall(opaque, {pointer}));
    return true;
}

// Every access gets at most 8-byte alignment, so an aligned SSE instruction only
// reaches the backend's own stack slots or a fixed address.
// Original data keeps its MIPS alignment.
struct Ptr32AlignCap : PassInfoMixin<Ptr32AlignCap>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        const Align cap(8);
        const DataLayout &layout = module.getDataLayout();
        bool changed = false;
        for (Function &function : module) {
            for (Instruction &inst : instructions(function)) {
                if (auto *load = dyn_cast<LoadInst>(&inst)) {
                    if (load->getAlign() > cap) {
                        load->setAlignment(cap);
                        changed = true;
                    }
                }
                else if (auto *store = dyn_cast<StoreInst>(&inst)) {
                    if (store->getAlign() > cap) {
                        store->setAlignment(cap);
                        changed = true;
                    }
                }
                else if (auto *transfer = dyn_cast<MemTransferInst>(&inst)) {
                    if (transfer->getDestAlign().valueOrOne() > cap) {
                        transfer->setDestAlignment(cap);
                        changed = true;
                    }
                    if (transfer->getSourceAlign().valueOrOne() > cap) {
                        transfer->setSourceAlignment(cap);
                        changed = true;
                    }
                    changed |= hideKnownAlign(transfer, 0, cap, layout);
                    changed |= hideKnownAlign(transfer, 1, cap, layout);
                }
                else if (auto *set = dyn_cast<MemSetInst>(&inst)) {
                    if (set->getDestAlign().valueOrOne() > cap) {
                        set->setDestAlignment(cap);
                        changed = true;
                    }
                    changed |= hideKnownAlign(set, 0, cap, layout);
                }
                else if (auto *call = dyn_cast<CallBase>(&inst)) {
                    // A byval alignment is the stack copy's too, part of the ABI; it stays.
                    for (unsigned i = 0; i < call->arg_size(); i++) {
                        MaybeAlign current = call->getParamAlign(i);
                        if (call->isByValArgument(i) || call->paramHasAttr(i, Attribute::InAlloca) ||
                            call->paramHasAttr(i, Attribute::Preallocated) || !current || *current <= cap)
                            continue;
                        call->removeParamAttr(i, Attribute::Alignment);
                        call->addParamAttr(i, Attribute::getWithAlignment(call->getContext(), cap));
                        changed = true;
                    }
                }
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

struct Ptr32Lower : PassInfoMixin<Ptr32Lower>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        Type *nativePtr = PointerType::get(module.getContext(), 0);
        bool changed = false;

        for (GlobalVariable &global : module.globals()) {
            if (!global.hasInitializer())
                continue;
            Constant *init = lowerInitializer(global.getInitializer());
            if (hasAddrSpaceCast(init))
                report_fatal_error(Twine("ptr32: ") + global.getName() +
                                   "'s initializer converts a pointer between widths, which no relocation holds");
            if (init != global.getInitializer()) {
                global.setInitializer(init);
                changed = true;
            }
        }

        for (Function &function : module) {
            if (function.isDeclaration())
                continue;
            SmallVector<Instruction *, 32> work;
            for (Instruction &inst : instructions(function))
                work.push_back(&inst);
            for (Instruction *inst : work) {
                if (auto *cast = dyn_cast<AddrSpaceCastInst>(inst)) {
                    if (Value *lowered = lowerVectorCast(cast)) {
                        cast->replaceAllUsesWith(lowered);
                        cast->eraseFromParent();
                        changed = true;
                    }
                    continue;
                }
                if (auto *mem = dyn_cast<MemIntrinsic>(inst)) {
                    changed |= lowerMemIntrinsic(mem, nativePtr);
                    continue;
                }
                // Atomics through a 32-bit pointer fail post-RA expansion.
                if (inst->isAtomic() && !isa<FenceInst>(inst)) {
                    unsigned index = isa<StoreInst>(inst) ? 1 : 0;
                    Value *address = inst->getOperand(index);
                    if (isPtr32(address->getType())) {
                        IRBuilder<> builder(inst);
                        inst->setOperand(index, builder.CreateAddrSpaceCast(address, nativePtr));
                        changed = true;
                    }
                    continue;
                }
                auto *call = dyn_cast<CallBase>(inst);
                if (!call)
                    continue;
                IRBuilder<> builder(call);
                Value *callee = call->getCalledOperand();
                if (isPtr32(callee->getType())) {
                    call->setCalledOperand(builder.CreateAddrSpaceCast(callee, nativePtr));
                    changed = true;
                }
                // A host callee reads a variadic pointer as 8 bytes.
                FunctionType *type = call->getFunctionType();
                if (!type->isVarArg())
                    continue;
                for (unsigned i = type->getNumParams(); i < call->arg_size(); ++i) {
                    Value *arg = call->getArgOperand(i);
                    if (!isPtr32(arg->getType()))
                        continue;
                    call->setArgOperand(i, builder.CreateAddrSpaceCast(arg, nativePtr));
                    changed = true;
                }
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// ASan and TSan skip accesses outside address space 0, so every load, store and
// atomic address is cast to it (a zero extension). Runs before clang's sanitizers.
struct Ptr32Widen : PassInfoMixin<Ptr32Widen>
{
    PreservedAnalyses run(Module &module, ModuleAnalysisManager &) {
        Type *nativePtr = PointerType::get(module.getContext(), 0);
        bool changed = false;
        for (Function &function : module) {
            for (Instruction &inst : instructions(function)) {
                unsigned index;
                if (isa<LoadInst>(inst) || isa<AtomicRMWInst>(inst) || isa<AtomicCmpXchgInst>(inst))
                    index = 0;
                else if (isa<StoreInst>(inst))
                    index = 1;
                else
                    continue;
                Value *address = inst.getOperand(index);
                if (!isPtr32(address->getType()))
                    continue;
                IRBuilder<> builder(&inst);
                inst.setOperand(index, builder.CreateAddrSpaceCast(address, nativePtr));
                changed = true;
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {LLVM_PLUGIN_API_VERSION, "ptr32-lower", "0.1", [](PassBuilder &builder) {
                builder.registerPipelineParsingCallback(
                    [](StringRef name, ModulePassManager &passes, ArrayRef<PassBuilder::PipelineElement>) {
                        if (name != "ptr32-lower")
                            return false;
                        passes.addPass(Ptr32Repair());
                        passes.addPass(Ptr32Thunk());
                        passes.addPass(Ptr32Check());
                        passes.addPass(Ptr32AlignCap());
                        passes.addPass(Ptr32Lower());
                        passes.addPass(Ptr32Widen());
                        return true;
                    });
                builder.registerPipelineStartEPCallback([](ModulePassManager &passes, OptimizationLevel) {
                    passes.addPass(Ptr32Repair());
                    passes.addPass(Ptr32Thunk());
                    passes.addPass(Ptr32Check());
                });
                builder.registerOptimizerLastEPCallback(
                    [](ModulePassManager &passes, OptimizationLevel, ThinOrFullLTOPhase) {
                        passes.addPass(Ptr32AlignCap());
                        passes.addPass(Ptr32Lower());
                        passes.addPass(Ptr32Widen());
                    });
            }};
}
