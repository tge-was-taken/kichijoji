// Marks every pointer declarator outside system headers `__ptr32 __uptr`, and
// refuses, unless listed, an indirect call returning a 32-bit pointer and a
// conversion between pointers whose pointees differ in a pointer's width.
//   ptr32_mark <in.i> <out> [--results <list>]... [--used <file>] [--target <triple>] [clang args...]
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticSema.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Lex/Lexer.h"
#include "clang/Rewrite/Core/Rewriter.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/raw_ostream.h"

#include <fstream>
#include <map>
#include <set>

using namespace clang;

namespace {

std::string g_out;
unsigned g_errors;
// Function pointer types whose pointer results may stay 32-bit, from --results lists.
std::set<std::string> g_results;
// The listed keys that matched a site, written to --used for the stale entry check.
std::set<std::string> g_used;
std::string g_marked;
// Errors the first parse dropped, and those in system headers, so a failed parse is not read as clean.
unsigned g_dropped;
unsigned g_system;

bool isListed(const std::string &key) {
    if (!g_results.count(key))
        return false;
    g_used.insert(key);
    return true;
}

void PrintError(const Diagnostic &info) {
    llvm::SmallString<256> text;
    info.FormatDiagnostic(text);
    std::string where = info.getLocation().isValid() && info.hasSourceManager()
                            ? info.getLocation().printToString(info.getSourceManager())
                            : std::string("<unknown>");
    llvm::errs() << where << ": error: " << text << "\n";
}

// The .i was preprocessed for LP64 and is parsed as x32, so system headers may
// fail their own size checks; only errors in code this tool rewrites count.
class ErrorFilter : public DiagnosticConsumer
{
  public:
    void HandleDiagnostic(DiagnosticsEngine::Level level, const Diagnostic &info) override {
        if (level < DiagnosticsEngine::Error)
            return;
        ++g_dropped;
        if (info.getLocation().isValid() && info.hasSourceManager() &&
            info.getSourceManager().isInSystemHeader(info.getLocation())) {
            ++g_system;
            return;
        }
        // A __ptr64 pointer is 8 bytes only in this parse; the real compile checks it.
        if (info.getID() == diag::err_typecheck_incompatible_nested_address_space)
            return;
        --g_dropped;
        PrintError(info);
        ++g_errors;
    }
};

class Marker : public RecursiveASTVisitor<Marker>
{
  public:
    Marker(SourceManager &sources, Rewriter &rewriter) : sources_(sources), rewriter_(rewriter) {
    }

    // A pointer already qualified __ptr32 or __ptr64 keeps what the source says.
    bool VisitAttributedTypeLoc(AttributedTypeLoc loc) {
        attr::Kind kind = loc.getTypePtr()->getAttrKind();
        if (kind != attr::Ptr32 && kind != attr::Ptr64)
            return true;
        TypeLoc inner = loc.getModifiedLoc();
        for (;;) {
            if (auto attributed = inner.getAs<AttributedTypeLoc>())
                inner = attributed.getModifiedLoc();
            else if (auto qualified = inner.getAs<QualifiedTypeLoc>())
                inner = qualified.getUnqualifiedLoc();
            else
                break;
        }
        auto pointer = inner.getAs<PointerTypeLoc>();
        if (!pointer || pointer.getStarLoc().isInvalid())
            return true;
        unsigned offset = sources_.getFileOffset(pointer.getStarLoc());
        marked_.insert(offset);
        if (kind == attr::Ptr32)
            narrow_.insert(offset);
        // A native function pointer is native all the way down: its parameters and result too.
        // A calling convention (Windows' __stdcall in GLAD_API_PTR) wraps the function type.
        TypeLoc pointee = pointer.getPointeeLoc();
        for (;;) {
            if (auto paren = pointee.getAs<ParenTypeLoc>())
                pointee = paren.getInnerLoc();
            else if (auto attributed = pointee.getAs<AttributedTypeLoc>())
                pointee = attributed.getModifiedLoc();
            else
                break;
        }
        if (kind == attr::Ptr64 && pointee.getAs<FunctionTypeLoc>()) {
            SourceRange range = pointee.getSourceRange();
            if (range.isValid() && !range.getBegin().isMacroID() && !range.getEnd().isMacroID())
                native_.push_back({sources_.getFileOffset(range.getBegin()), sources_.getFileOffset(range.getEnd())});
        }
        return true;
    }

    bool VisitPointerTypeLoc(PointerTypeLoc loc) {
        SourceLocation star = loc.getStarLoc();
        if (star.isInvalid() || star.isMacroID() || sources_.isInSystemHeader(star))
            return true;
        unsigned offset = sources_.getFileOffset(star);
        for (const auto &range : native_)
            if (offset >= range.first && offset <= range.second)
                return true;
        if (!marked_.insert(offset).second)
            return true;
        narrow_.insert(offset);
        rewriter_.InsertTextAfterToken(star, " __ptr32 __uptr ");
        return true;
    }

    bool TraverseFunctionDecl(FunctionDecl *decl) {
        FunctionDecl *outer = function_;
        function_ = decl;
        bool result = RecursiveASTVisitor::TraverseFunctionDecl(decl);
        function_ = outer;
        return result;
    }

    bool VisitCallExpr(CallExpr *call) {
        SourceLocation where = call->getBeginLoc();
        if (call->getDirectCallee() || where.isInvalid() || sources_.isInSystemHeader(where))
            return true;
        if (!call->getCallee()->getType()->isPointerType() || !call->getType()->isPointerType())
            return true;
        calls_.push_back({call, function_});
        return true;
    }

    // A call through a function pointer whose pointer result is 32-bit here: a
    // native callee returns 64 bits and the caller keeps the low half unchecked.
    void CheckCalls(ASTContext &context) {
        for (auto [call, caller] : calls_) {
            std::string key;
            TypeLoc callee = CalleeLoc(call->getCallee(), key);
            FunctionTypeLoc function = callee ? FindFunction(callee, key) : FunctionTypeLoc();
            std::string where = sources_.getSpellingLoc(call->getBeginLoc()).printToString(sources_);
            // A cast names the type asm2c read from the IDB. Both bodies it can reach return 32-bit pointers: the
            // translation of the game function, and the native body of a replace.tsv row (native_cpp.h).
            if (isa<ExplicitCastExpr>(call->getCallee()->IgnoreParenImpCasts()))
                continue;
            if (!function) {
                llvm::errs() << where << ": error: ptr32: cannot find the declared type of this call's callee\n";
                ++g_errors;
                continue;
            }
            // A cast to a type with no typedef is named by the function it is in.
            if (key.empty())
                key = (caller ? caller->getName().str() : std::string("<file scope>")) + ".cast";
            if (!NarrowResult(function.getReturnLoc()) || isListed(key))
                continue;
            llvm::errs() << where << ": error: ptr32: a call through '" << key
                         << "' returns a 32-bit pointer, cut unchecked if the callee is native; "
                         << "make the result SMT_PTR64 or list the type in tools/ptr32/pointer_results.txt\n";
            ++g_errors;
        }
    }

    static TypeLoc Peel(TypeLoc loc, std::string *key) {
        for (;;) {
            if (auto paren = loc.getAs<ParenTypeLoc>())
                loc = paren.getInnerLoc();
            else if (auto attributed = loc.getAs<AttributedTypeLoc>())
                loc = attributed.getModifiedLoc();
            else if (auto qualified = loc.getAs<QualifiedTypeLoc>())
                loc = qualified.getUnqualifiedLoc();
            else if (auto type = loc.getAs<TypedefTypeLoc>()) {
                TypeSourceInfo *info = type.getDecl()->getTypeSourceInfo();
                if (!info)
                    return TypeLoc();
                if (key && key->empty())
                    *key = type.getDecl()->getName().str();
                loc = info->getTypeLoc();
            }
            else
                return loc;
        }
    }

    // The function type under a callee's pointers and arrays.
    static FunctionTypeLoc FindFunction(TypeLoc loc, std::string &key) {
        for (;;) {
            loc = Peel(loc, &key);
            if (!loc)
                return FunctionTypeLoc();
            if (auto function = loc.getAs<FunctionTypeLoc>())
                return function;
            if (auto pointer = loc.getAs<PointerTypeLoc>())
                loc = pointer.getPointeeLoc();
            else if (auto array = loc.getAs<ArrayTypeLoc>())
                loc = array.getElementLoc();
            else
                return FunctionTypeLoc();
        }
    }

    static std::string DeclKey(const ValueDecl *decl) {
        std::string name = decl->getName().str();
        if (auto *field = dyn_cast<FieldDecl>(decl)) {
            const RecordDecl *record = field->getParent();
            std::string owner = record->getName().str();
            if (owner.empty())
                if (const TypedefNameDecl *named = record->getTypedefNameForAnonDecl())
                    owner = named->getName().str();
            return owner + "." + name;
        }
        if (auto *function = dyn_cast<FunctionDecl>(decl->getDeclContext()))
            return function->getName().str() + "." + name;
        return name;
    }

    // The written type of the expression a call goes through. key names it in a list:
    // the first typedef on the way to the function type, else the declaration.
    static TypeLoc CalleeLoc(const Expr *callee, std::string &key) {
        callee = callee->IgnoreParenImpCasts();
        const ValueDecl *decl = nullptr;
        if (auto *ref = dyn_cast<DeclRefExpr>(callee))
            decl = ref->getDecl();
        else if (auto *member = dyn_cast<MemberExpr>(callee))
            decl = member->getMemberDecl();
        else if (auto *subscript = dyn_cast<ArraySubscriptExpr>(callee))
            return CalleeLoc(subscript->getBase(), key);
        else if (auto *unary = dyn_cast<UnaryOperator>(callee)) {
            if (unary->getOpcode() == UO_Deref)
                return CalleeLoc(unary->getSubExpr(), key);
        }
        else if (auto *cast = dyn_cast<ExplicitCastExpr>(callee))
            return cast->getTypeInfoAsWritten()->getTypeLoc();
        auto *declarator = dyn_cast_or_null<DeclaratorDecl>(decl);
        if (!declarator || !declarator->getTypeSourceInfo())
            return TypeLoc();
        TypeLoc loc = declarator->getTypeSourceInfo()->getTypeLoc();
        std::string typedefName;
        FindFunction(loc, typedefName);
        key = typedefName.empty() ? DeclKey(decl) : typedefName;
        return loc;
    }

  private:
    bool NarrowResult(TypeLoc result) {
        result = Peel(result, nullptr);
        auto pointer = result ? result.getAs<PointerTypeLoc>() : PointerTypeLoc();
        if (!pointer || pointer.getStarLoc().isInvalid() || pointer.getStarLoc().isMacroID())
            return false;
        return narrow_.count(sources_.getFileOffset(pointer.getStarLoc())) != 0;
    }

    SourceManager &sources_;
    Rewriter &rewriter_;
    std::set<unsigned> marked_;
    std::set<unsigned> narrow_;
    std::vector<std::pair<unsigned, unsigned>> native_;
    std::vector<std::pair<const CallExpr *, const FunctionDecl *>> calls_;
    FunctionDecl *function_ = nullptr;
};

class Consumer : public ASTConsumer
{
  public:
    explicit Consumer(Rewriter &rewriter) : rewriter_(rewriter) {
    }
    void HandleTranslationUnit(ASTContext &context) override {
        Marker marker(context.getSourceManager(), rewriter_);
        marker.TraverseAST(context);
        marker.CheckCalls(context);
    }

  private:
    Rewriter &rewriter_;
};

class Action : public ASTFrontendAction
{
  public:
    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &compiler, StringRef) override {
        rewriter_.setSourceMgr(compiler.getSourceManager(), compiler.getLangOpts());
        compiler.getDiagnostics().setClient(new ErrorFilter(), true);
        return std::make_unique<Consumer>(rewriter_);
    }
    void EndSourceFileAction() override {
        SourceManager &sources = rewriter_.getSourceMgr();
        std::error_code error;
        llvm::raw_fd_ostream out(g_out, error);
        if (error) {
            llvm::errs() << "ptr32_mark: cannot write " << g_out << "\n";
            std::exit(1);
        }
        const llvm::RewriteBuffer *buffer = rewriter_.getRewriteBufferFor(sources.getMainFileID());
        g_marked = buffer ? std::string(buffer->begin(), buffer->end())
                          : sources.getBufferData(sources.getMainFileID()).str();
        out << g_marked;
    }

  private:
    Rewriter rewriter_;
};

// Second parse, of the marked text as the real target: every pointer has its
// true width. A conversion between pointers is checked at run time only at its
// top level, by the pass's narrowing check or a function's thunk. Below that, a
// pointer the callee reads as 8 bytes and the caller wrote as 4 (an out
// parameter, a struct of pointers, a callback's argument) is refused here.
class Widths : public RecursiveASTVisitor<Widths>
{
  public:
    Widths(ASTContext &context) : context_(context), sources_(context.getSourceManager()) {
    }

    bool TraverseFunctionDecl(FunctionDecl *decl) {
        FunctionDecl *outer = function_;
        function_ = decl;
        bool result = RecursiveASTVisitor::TraverseFunctionDecl(decl);
        function_ = outer;
        return result;
    }

    bool VisitCallExpr(CallExpr *call) {
        for (unsigned i = 0; i < call->getNumArgs(); ++i)
            args_[call->getArg(i)] = {call, i + 1};
        return true;
    }

    bool VisitCastExpr(CastExpr *cast) {
        SourceLocation where = cast->getExprLoc();
        if (where.isInvalid() || sources_.isInSystemHeader(sources_.getSpellingLoc(where)))
            return true;
        if (cast->getType()->isPointerType())
            casts_.push_back({cast, function_});
        return true;
    }

    // After the walk, so every call's arguments are known. A chain of casts is
    // judged from its innermost operand to its outermost type, so a pass through
    // void * hides nothing.
    void Report() {
        for (auto [cast, function] : casts_) {
            const Expr *outer = cast;
            bool inner = false;
            for (;;) {
                auto parents = context_.getParents(*outer);
                const Expr *up = parents.size() == 1 ? parents[0].get<Expr>() : nullptr;
                if (!up || !(isa<ParenExpr>(up) || isa<CastExpr>(up)))
                    break;
                if (isa<CastExpr>(up) && up->getType()->isPointerType())
                    inner = true;
                outer = up;
            }
            if (inner)
                continue;
            const Expr *origin = cast->getSubExpr()->IgnoreParenCasts();
            QualType to = cast->getType(), from = origin->getType();
            if (from->isFunctionType())
                from = context_.getPointerType(from);
            if (!from->isPointerType() || context_.hasSameType(to, from))
                continue;
            QualType toPointee = to->getPointeeType(), fromPointee = from->getPointeeType();
            bool differs;
            if (toPointee->isFunctionType() && fromPointee->isFunctionType())
                differs = FunctionDiffers(fromPointee, toPointee, NamesFunction(origin));
            else
                differs = Differs(fromPointee, toPointee, 0);
            int untyped = differs ? 0 : Untyped(fromPointee, toPointee);
            if (!differs && !untyped)
                continue;
            std::string key, what;
            auto arg = args_.find(outer);
            auto *result = dyn_cast<CallExpr>(origin);
            if (untyped < 0 && result) {
                std::string callee;
                if (const FunctionDecl *direct = result->getDirectCallee())
                    callee = direct->getName().str();
                else
                    Marker::CalleeLoc(result->getCallee(), callee);
                if (callee.empty())
                    callee = (function ? function->getName().str() : std::string("<file scope>")) + ".cast";
                key = callee + ":0";
                what = "the result of a call through '" + callee + "'";
            }
            else if (arg != args_.end()) {
                const CallExpr *call = arg->second.first;
                std::string callee;
                if (const FunctionDecl *direct = call->getDirectCallee())
                    callee = direct->getName().str();
                else
                    Marker::CalleeLoc(call->getCallee(), callee);
                if (callee.empty())
                    callee = (function ? function->getName().str() : std::string("<file scope>")) + ".cast";
                key = callee + ":" + std::to_string(arg->second.second);
                what = "argument " + std::to_string(arg->second.second) + " of a call through '" + callee + "'";
            }
            else {
                key = (function ? function->getName().str() : std::string("<file scope>")) + ".convert";
                what = "a conversion";
            }
            if (isListed(key))
                continue;
            std::string where = sources_.getSpellingLoc(cast->getExprLoc()).printToString(sources_);
            if (untyped) {
                // One write, so parallel survey runs do not interleave a line.
                llvm::errs() << where + ": error: ptr32: " + what + " converts '" + from.getAsString() + "' to '" +
                                    cast->getType().getAsString() + "', so " +
                                    (untyped > 0 ? "native code gets 32-bit pointers"
                                                 : "marked code reads 32-bit pointers in native memory") +
                                    " behind an untyped pointer; list '" + key +
                                    "' in tools/ptr32/pointer_results.txt if the callee only copies bytes, the "
                                    "memory is fresh, or the pointer only comes back to marked code\n";
                ++g_errors;
                continue;
            }
            llvm::errs() << where << ": error: ptr32: " << what << " converts '" << from.getAsString()
                         << "' to '" << cast->getType().getAsString()
                         << "', which differ in a pointer's width below the top; make the pointer SMT_PTR64 or list '"
                         << key << "' in tools/ptr32/pointer_results.txt\n";
            ++g_errors;
        }
    }

  private:
    static bool Wide(QualType pointee) {
        return pointee.getAddressSpace() != LangAS::ptr32_uptr && pointee.getAddressSpace() != LangAS::ptr32_sptr;
    }

    // A named function converts through a thunk, which fixes its own pointer
    // parameters and result; a function pointer value converts as it is.
    static bool NamesFunction(const Expr *expr) {
        expr = expr->IgnoreParenImpCasts();
        if (auto *unary = dyn_cast<UnaryOperator>(expr))
            if (unary->getOpcode() == UO_AddrOf)
                expr = unary->getSubExpr()->IgnoreParenImpCasts();
        auto *ref = dyn_cast<DeclRefExpr>(expr);
        return ref && isa<FunctionDecl>(ref->getDecl());
    }

    // 1 for a 64-bit pointer anywhere in a record's own bytes, 2 for a 32-bit one.
    unsigned Flavor(QualType type, unsigned depth) {
        type = context_.getBaseElementType(type.getCanonicalType());
        if (depth > 16)
            return 0;
        if (auto *pointer = type->getAs<PointerType>())
            return Wide(pointer->getPointeeType()) ? 1 : 2;
        const RecordType *record = type->getAs<RecordType>();
        if (!record || !record->getDecl()->getDefinition())
            return 0;
        unsigned flavor = 0;
        for (const FieldDecl *field : record->getDecl()->getDefinition()->fields())
            flavor |= Flavor(field->getType(), depth + 1);
        return flavor;
    }

    // 1 when a native void * is given an object holding a 32-bit pointer, -1 when one
    // is taken as such an object; the callee or the source reads it at the other width.
    int Untyped(QualType from, QualType to) {
        if (to->isVoidType() && Wide(to) && !from->isVoidType() && (Flavor(from, 0) & 2))
            return 1;
        if (from->isVoidType() && Wide(from) && !to->isVoidType() && (Flavor(to, 0) & 2))
            return -1;
        return 0;
    }

    // Whether the objects two pointers point at differ in a pointer's width.
    bool Differs(QualType a, QualType b, unsigned depth) {
        if (depth > 16)
            return false;
        a = a.getCanonicalType().getUnqualifiedType();
        b = b.getCanonicalType().getUnqualifiedType();
        a = context_.removeAddrSpaceQualType(a);
        b = context_.removeAddrSpaceQualType(b);
        if (context_.hasSameType(a, b))
            return false;
        if (a->isPointerType() && b->isPointerType()) {
            QualType pa = a->getPointeeType(), pb = b->getPointeeType();
            return Wide(pa) != Wide(pb) || Differs(pa, pb, depth + 1);
        }
        if (a->isFunctionType() && b->isFunctionType())
            return FunctionDiffers(a, b, false);
        if (a->isArrayType() && b->isArrayType())
            return Differs(context_.getBaseElementType(a), context_.getBaseElementType(b), depth + 1);
        if (a->isRecordType() && b->isRecordType()) {
            unsigned fa = Flavor(a, 0), fb = Flavor(b, 0);
            return fa && fb && fa != fb;
        }
        return false;
    }

    // A parameter or result; topOk when a thunk converts its top-level pointer.
    bool SlotDiffers(QualType a, QualType b, bool topOk) {
        a = a.getCanonicalType();
        b = b.getCanonicalType();
        if (a->isPointerType() && b->isPointerType()) {
            QualType pa = a->getPointeeType(), pb = b->getPointeeType();
            return (!topOk && Wide(pa) != Wide(pb)) || Differs(pa, pb, 1);
        }
        return Differs(a, b, 1);
    }

    bool FunctionDiffers(QualType a, QualType b, bool topOk) {
        auto *fa = a->getAs<FunctionType>(), *fb = b->getAs<FunctionType>();
        if (SlotDiffers(fa->getReturnType(), fb->getReturnType(), topOk))
            return true;
        auto *pa = dyn_cast<FunctionProtoType>(fa), *pb = dyn_cast<FunctionProtoType>(fb);
        if (!pa || !pb)
            return false;
        for (unsigned i = 0; i < pa->getNumParams() && i < pb->getNumParams(); ++i)
            if (SlotDiffers(pa->getParamType(i), pb->getParamType(i), topOk))
                return true;
        return false;
    }

    ASTContext &context_;
    SourceManager &sources_;
    std::map<const Expr *, std::pair<const CallExpr *, unsigned>> args_;
    std::vector<std::pair<const CastExpr *, const FunctionDecl *>> casts_;
    FunctionDecl *function_ = nullptr;
};

class WidthsConsumer : public ASTConsumer
{
  public:
    void HandleTranslationUnit(ASTContext &context) override {
        Widths widths(context);
        widths.TraverseAST(context);
        widths.Report();
    }
};

class WidthsAction : public ASTFrontendAction
{
  public:
    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &, StringRef) override {
        return std::make_unique<WidthsConsumer>();
    }
};

bool ReadResults(const char *path) {
    std::ifstream text(path);
    if (!text) {
        llvm::errs() << "ptr32_mark: cannot read " << path << "\n";
        return false;
    }
    std::string line;
    while (std::getline(text, line)) {
        line = line.substr(0, line.find('#'));
        size_t begin = line.find_first_not_of(" \t");
        if (begin == std::string::npos)
            continue;
        size_t end = line.find_last_not_of(" \t");
        g_results.insert(line.substr(begin, end - begin + 1));
    }
    return true;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        llvm::errs() << "usage: ptr32_mark <in.i> <out.i> [--results <list>]... [--used <file>] [--target <triple>] "
                        "[clang args...]\n";
        return 2;
    }
    g_out = argv[2];
    std::string used, target = "x86_64-linux-gnu";
    std::vector<std::string> args = {"-fms-extensions", "-Wno-everything", "-fsyntax-only"};
    int i = 3;
    for (; i + 1 < argc; i += 2) {
        std::string option = argv[i];
        if (option == "--results") {
            if (!ReadResults(argv[i + 1]))
                return 1;
        }
        else if (option == "--used")
            used = argv[i + 1];
        else if (option == "--target")
            target = argv[i + 1];
        else
            break;
    }
    // Flags after the options go to both parses.
    std::vector<std::string> flags(argv + i, argv + argc);
    args.push_back("-std=gnu99");
    args.insert(args.end(), flags.begin(), flags.end());
    auto file = llvm::MemoryBuffer::getFile(argv[1]);
    if (!file) {
        llvm::errs() << "ptr32_mark: cannot read " << argv[1] << "\n";
        return 1;
    }
    // Marked with 32-bit pointers so the game's layout assertions hold and the AST is whole.
    std::vector<std::string> marking = args;
    marking.insert(marking.begin(), "--target=x86_64-linux-gnux32");
    if (!tooling::runToolOnCodeWithArgs(std::make_unique<Action>(), (*file)->getBuffer(), marking, argv[1]) &&
        g_errors == 0 && g_dropped == 0) {
        llvm::errs() << "ptr32_mark: could not parse " << argv[1] << " to mark it (" << g_system
                     << " errors in system headers)\n";
        return 1;
    }
    std::vector<std::string> real = args;
    real.insert(real.begin(), "--target=" + target);
    std::string marked = std::string(argv[1]) + ".marked.i";
    if (!tooling::runToolOnCodeWithArgs(std::make_unique<WidthsAction>(), g_marked, real, marked)) {
        llvm::errs() << "ptr32_mark: could not parse the marked text of " << argv[1] << " as " << target << "\n";
        ++g_errors;
    }
    if (!used.empty()) {
        std::ofstream keys(used);
        for (const std::string &key : g_used)
            keys << key << "\n";
        if (!keys) {
            llvm::errs() << "ptr32_mark: cannot write " << used << "\n";
            return 1;
        }
    }
    return g_errors == 0 ? 0 : 1;
}
