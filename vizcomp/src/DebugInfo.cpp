// Debug information (-g, on by default in --debug builds): LLVM debug metadata that clang turns into CodeView,
// and the linker into a PDB, so Visual Studio, VS Code and WinDbg can step through .vc source, stop on its lines,
// and show locals, parameters, globals and fields with VIZC's types. runtime/vizc.natvis (embedded in the PDB)
// shows strings as text and arrays, hashtables, pointers, mutexes and threads by their contents.
//
// Locations: as statements are emitted, emitStmt writes a marker line ("  ;@dbg !N") into the function body.
// When the function is finished, attachLocations removes the markers and gives every instruction the location
// of the marker before it (`, !dbg !N`), so no emitting code has to know about debug info.
#include "IrGen.h"

#include <filesystem>

namespace viz {

namespace fs = std::filesystem;

static std::string diQuote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\' || c < 32 || c >= 127) {
            char buf[4];
            std::snprintf(buf, sizeof buf, "\\%02X", c);
            out += buf;
        } else out += static_cast<char>(c);
    }
    return out + "\"";
}

std::string IrGen::meta(const std::string& node) {
    std::string id = "!" + std::to_string(++metaCounter_);
    meta_ << id << " = " << node << "\n";
    return id;
}

std::string IrGen::diFile(int file) {
    auto it = diFiles_.find(file);
    if (it != diFiles_.end()) return it->second;
    std::error_code ec;
    fs::path p = fs::absolute(diag_.fileName(file), ec);
    std::string id = meta("!DIFile(filename: " + diQuote(p.filename().string()) +
                          ", directory: " + diQuote(p.parent_path().string()) + ")");
    diFiles_[file] = id;
    return id;
}

// The metadata for a VIZC type (see the file comment for how each is shown). Recursive types work, as a
// struct's id is recorded before its fields are.
std::string IrGen::diType(const Type* t) {
    if (!t || t->isVoid()) return "null";
    auto it = diTypes_.find(t);
    if (it != diTypes_.end()) return it->second;
    auto basic = [&](const std::string& name, unsigned bits, const char* enc) {
        return meta("!DIBasicType(name: " + diQuote(name) + ", size: " + std::to_string(bits) + ", encoding: " + enc + ")");
    };
    std::string bits = std::to_string(typeSize(t) * 8);
    if (t->typedefBase) {
        std::string base = diType(t->typedefBase);
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: " + diQuote(t->name) + ", file: " +
                                  diFile(0) + ", baseType: " + base + ")");
    }
    // A struct-like type: its id first (fields may refer back to it), then its members.
    struct Member {
        std::string name, type;
        unsigned offset, bits;
    };
    auto composite = [&](const char* tag, const std::string& name, const std::vector<Member>& members, int line,
                         int file, std::string id = "") {
        if (id.empty()) id = "!" + std::to_string(++metaCounter_);
        diTypes_[t] = id;
        std::string elems;
        for (auto& m : members) {
            elems += (elems.empty() ? "" : ", ") +
                     meta("!DIDerivedType(tag: DW_TAG_member, name: " + diQuote(m.name) + ", scope: " + id +
                          ", file: " + diFile(file) + ", baseType: " + m.type + ", size: " + std::to_string(m.bits) +
                          ", offset: " + std::to_string(m.offset) + ")");
        }
        std::string fileId = diFile(file); // (before writing: it may add a node)
        meta_ << id << " = distinct !DICompositeType(tag: " << tag << ", name: " << diQuote(name) << ", file: "
              << fileId << ", line: " << line << ", size: " << bits << ", align: " << typeAlign(t) * 8
              << ", elements: !{" << elems << "}, identifier: " << diQuote(name) << ")\n";
        return id;
    };
    std::string voidPtr = diVoidPtr();
    switch (t->kind) {
    case TypeKind::I8: case TypeKind::I16: case TypeKind::I32: case TypeKind::I64:
        return diTypes_[t] = basic(t->name, t->bits, "DW_ATE_signed");
    case TypeKind::U8: case TypeKind::U16: case TypeKind::U32: case TypeKind::U64:
        return diTypes_[t] = basic(t->name, t->bits, "DW_ATE_unsigned");
    case TypeKind::F32: case TypeKind::F64: return diTypes_[t] = basic(t->name, t->bits, "DW_ATE_float");
    case TypeKind::Bool: return diTypes_[t] = basic("bool", 8, "DW_ATE_boolean");
    case TypeKind::Enum: {
        std::string elems;
        for (auto& e : t->enumDecl->entries)
            elems += (elems.empty() ? "" : ", ") +
                     meta("!DIEnumerator(name: " + diQuote(e.name) + ", value: " + std::to_string(e.value) + ")");
        std::string base = diType(t->elem ? t->elem : Type::i32());
        return diTypes_[t] = meta("!DICompositeType(tag: DW_TAG_enumeration_type, name: " + diQuote(t->name) +
                                  ", file: " + diFile(t->enumDecl->loc.file) + ", line: " +
                                  std::to_string(t->enumDecl->loc.line) + ", baseType: " + base + ", size: " + bits +
                                  ", elements: !{" + elems + "}, identifier: " + diQuote(t->name) + ")");
    }
    case TypeKind::Struct: {
        const StructDecl& sd = *t->structDecl;
        std::string id = "!" + std::to_string(++metaCounter_);
        diTypes_[t] = id; // before the fields, which may refer back to it
        std::vector<Member> members;
        // Field types first, so their nodes don't interleave with this one's (any order works; this reads better).
        for (size_t i = 0; i < sd.fields.size(); ++i) {
            const FieldDecl& f = sd.fields[i];
            const Type* ft = f.type.type;
            std::string type = f.type.isRef ? diRefType(ft) : diType(ft);
            unsigned size = f.type.isRef ? 64 : typeSize(ft) * 8;
            members.push_back({f.name, type, sd.isUnion ? 0 : fieldOffset(t, i) * 8, size});
        }
        return composite(sd.isUnion ? "DW_TAG_union_type" : "DW_TAG_structure_type", t->name, members,
                         sd.builtin ? 0 : sd.loc.line, sd.builtin ? 0 : sd.loc.file, id);
    }
    case TypeKind::Array: {
        std::string elem = diType(t->elem);
        std::string range = meta("!DISubrange(count: " + std::to_string(t->count) + ")");
        return diTypes_[t] = meta("!DICompositeType(tag: DW_TAG_array_type, baseType: " + elem + ", size: " + bits +
                                  ", elements: !{" + range + "})");
    }
    case TypeKind::String: {
        std::string byte = diByte();
        std::string data = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + byte + ", size: 64)");
        return composite("DW_TAG_structure_type", "string",
                         {{"size", diType(Type::i32()), 0, 32}, {"capacity", diType(Type::i32()), 32, 32},
                          {"data", data, 64, 64}},
                         0, 0);
    }
    case TypeKind::DynArray: {
        std::string elem = diType(t->elem);
        std::string data = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + elem + ", size: 64)");
        return composite("DW_TAG_structure_type", t->name,
                         {{"size", diType(Type::i32()), 0, 32}, {"capacity", diType(Type::i32()), 32, 32},
                          {"data", data, 64, 64}},
                         0, 0);
    }
    case TypeKind::HashTable: {
        // Slots: the hash, a used flag at byte 8, then the item (see runtime/vizrt.c).
        unsigned size = t->elemIsRef ? 8 : typeSize(t->elem);
        unsigned align = t->elemIsRef ? 8 : typeAlign(t->elem);
        unsigned itemOffset = (9 + align - 1) / align * align;
        unsigned slotAlign = align > 8 ? align : 8;
        unsigned slotSize = (itemOffset + size + slotAlign - 1) / slotAlign * slotAlign;
        std::string item = t->elemIsRef ? diRefType(t->elem) : diType(t->elem);
        std::string slotId = "!" + std::to_string(++metaCounter_);
        std::string m1 = meta("!DIDerivedType(tag: DW_TAG_member, name: \"hash\", scope: " + slotId + ", baseType: " +
                              diType(Type::i64()) + ", size: 64, offset: 0)");
        std::string m2 = meta("!DIDerivedType(tag: DW_TAG_member, name: \"used\", scope: " + slotId + ", baseType: " +
                              diType(Type::boolean()) + ", size: 8, offset: 64)");
        std::string m3 = meta("!DIDerivedType(tag: DW_TAG_member, name: \"item\", scope: " + slotId + ", baseType: " +
                              item + ", size: " + std::to_string(size * 8) + ", offset: " +
                              std::to_string(itemOffset * 8) + ")");
        std::string fileId = diFile(0);
        meta_ << slotId << " = distinct !DICompositeType(tag: DW_TAG_structure_type, name: " << diQuote(t->name + ".slot")
              << ", file: " << fileId << ", size: " << slotSize * 8 << ", elements: !{" << m1 << ", " << m2 << ", "
              << m3 << "}, identifier: " << diQuote(t->name + ".slot") << ")\n";
        std::string data = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + slotId + ", size: 64)");
        return composite("DW_TAG_structure_type", t->name,
                         {{"size", diType(Type::i32()), 0, 32}, {"capacity", diType(Type::i32()), 32, 32},
                          {"data", data, 64, 64}},
                         0, 0);
    }
    case TypeKind::Pointer: {
        std::string rt = reflectStruct_ ? meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " +
                                               diType(reflectStruct_) + ", size: 64)")
                                        : voidPtr;
        return composite("DW_TAG_structure_type", "pointer", {{"object", voidPtr, 0, 64}, {"type", rt, 64, 64}}, 0, 0);
    }
    case TypeKind::Interface: // { object, vtable }: the vtable starts with the object's reflect_type
        return composite("DW_TAG_structure_type", t->name, {{"object", voidPtr, 0, 64}, {"vtable", voidPtr, 64, 64}}, 0, 0);
    case TypeKind::Function: {
        // { captures (or a heap block), destroy, action }: the action shows as the lambda's name.
        std::string bytes = meta("!DICompositeType(tag: DW_TAG_array_type, baseType: " + diByte() +
                                 ", size: 128, elements: !{" + meta("!DISubrange(count: 16)") + "})");
        std::string sig = meta("!DISubroutineType(types: !{null})");
        std::string fnPtr = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + sig + ", size: 64)");
        return composite("DW_TAG_structure_type", "function<" + t->name + ">",
                         {{"captures", bytes, 0, 128}, {"destroy", fnPtr, 128, 64}, {"action", fnPtr, 192, 64}}, 0, 0);
    }
    case TypeKind::Atomic: // shown as the value it holds
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: " + diQuote(t->name) + ", file: " +
                                  diFile(0) + ", baseType: " + diType(t->elem) + ")");
    case TypeKind::AtomicFlag:
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: \"atomic_flag\", file: " + diFile(0) +
                                  ", baseType: " + diType(Type::boolean()) + ")");
    case TypeKind::Mutex:
        return composite("DW_TAG_structure_type", "mutex",
                         {{"lock", voidPtr, 0, 64}, {"owner", diType(Type::i32()), 64, 32},
                          {"count", diType(Type::i32()), 96, 32}},
                         0, 0);
    case TypeKind::Semaphore:
        return composite("DW_TAG_structure_type", "semaphore",
                         {{"lock", voidPtr, 0, 64}, {"cv", voidPtr, 64, 64}, {"count", diType(Type::i32()), 128, 32},
                          {"max", diType(Type::i32()), 160, 32}},
                         0, 0);
    case TypeKind::Thread: {
        // The runtime's record (its full type comes from the runtime's own debug info, by name).
        std::string rec = meta("!DICompositeType(tag: DW_TAG_structure_type, name: \"vizc_thread_rec\", file: " +
                               diFile(0) + ", flags: DIFlagFwdDecl)");
        std::string p = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + rec + ", size: 64)");
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: \"thread\", file: " + diFile(0) +
                                  ", baseType: " + p + ")");
    }
    case TypeKind::File: case TypeKind::Dir:
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: " + diQuote(t->name) + ", file: " +
                                  diFile(0) + ", baseType: " + voidPtr + ")");
    case TypeKind::RawPtr:
        return diTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_typedef, name: \"rawptr\", file: " + diFile(0) +
                                  ", baseType: " + voidPtr + ")");
    default: return diTypes_[t] = voidPtr; // the lock guard of lock (m) { }
    }
}

std::string IrGen::diRefType(const Type* t) {
    auto it = diRefTypes_.find(t);
    if (it != diRefTypes_.end()) return it->second;
    std::string base = diType(t);
    return diRefTypes_[t] = meta("!DIDerivedType(tag: DW_TAG_reference_type, baseType: " + base + ", size: 64)");
}

std::string IrGen::diVoidPtr() {
    if (diVoidPtr_.empty()) diVoidPtr_ = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)");
    return diVoidPtr_;
}

std::string IrGen::diByte() {
    if (diByte_.empty()) diByte_ = meta("!DIBasicType(name: \"u8\", size: 8, encoding: DW_ATE_unsigned_char)");
    return diByte_;
}

// The subprogram for a function, whose locations and variables are in its scope.
void IrGen::beginDebugFunction(const FuncDecl& fn, const std::string& displayName) {
    std::string types = fn.ret.isRef ? diRefType(fn.ret.type) : diType(fn.ret.type);
    for (auto& p : fn.params) types += ", " + (p.type.isRef ? diRefType(p.type.type) : diType(p.type.type));
    std::string sig = meta("!DISubroutineType(types: !{" + types + "})");
    std::string id = "!" + std::to_string(++metaCounter_);
    std::string link = fn.irName.substr(1);
    if (!link.empty() && link[0] == '"') link = link.substr(1, link.size() - 2);
    std::string fileId = diFile(fn.loc.file);
    meta_ << id << " = distinct !DISubprogram(name: " << diQuote(displayName) << ", linkageName: " << diQuote(link)
          << ", scope: " << fileId << ", file: " << fileId << ", line: " << fn.loc.line
          << ", type: " << sig << ", scopeLine: " << fn.loc.line << ", spFlags: DISPFlagDefinition"
          << (optimized_ ? " | DISPFlagOptimized" : "") << ", unit: " << cu_ << ")\n";
    subprogram_ = id;
    diScopes_.assign(1, id);
    diFileOfFn_ = fn.loc.file;
    locCache_.clear();
    fnLoc_ = dbgLocation(fn.loc);
}

// A location in the current scope: "!N" (one node per line, column and scope).
std::string IrGen::dbgLocation(const SourceLoc& loc) {
    std::string key = std::to_string(loc.line) + ":" + std::to_string(loc.col) + ":" + diScopes_.back();
    auto it = locCache_.find(key);
    if (it != locCache_.end()) return it->second;
    return locCache_[key] = meta("!DILocation(line: " + std::to_string(loc.line) + ", column: " +
                                 std::to_string(loc.col) + ", scope: " + diScopes_.back() + ")");
}

void IrGen::dbgMark(const SourceLoc& loc) {
    if (dbg_ && !subprogram_.empty()) body_ << "  ;@dbg " << dbgLocation(loc) << "\n";
}

void IrGen::dbgPushScope(const SourceLoc& loc) {
    if (!dbg_ || subprogram_.empty()) return;
    diScopes_.push_back(meta("distinct !DILexicalBlock(scope: " + diScopes_.back() + ", file: " +
                             diFile(diFileOfFn_) + ", line: " + std::to_string(loc.line) + ", column: " +
                             std::to_string(loc.col) + ")"));
}

void IrGen::dbgPopScope() {
    if (dbg_ && diScopes_.size() > 1) diScopes_.pop_back();
}

// A variable whose value is in the stack slot `slot` (a reference's slot holds its object's address).
// argNo: 1, 2, ... for parameters; 0 for locals.
void IrGen::dbgDeclare(const std::string& slot, const std::string& name, const std::string& type,
                       const SourceLoc& loc, int argNo, const char* flags) {
    if (!dbg_ || subprogram_.empty()) return;
    std::string var = meta("!DILocalVariable(name: " + diQuote(name) + (argNo ? ", arg: " + std::to_string(argNo) : "") +
                           ", scope: " + diScopes_.back() + ", file: " + diFile(diFileOfFn_) + ", line: " +
                           std::to_string(loc.line) + ", type: " + type + (flags ? std::string(", flags: ") + flags : "") +
                           ")");
    body_ << "  call void @llvm.dbg.declare(metadata ptr " << slot << ", metadata " << var
          << ", metadata !DIExpression()), !dbg " << dbgLocation(loc) << "\n";
}

void IrGen::dbgDeclareVar(const VarSymbol& sym, const SourceLoc& loc, int argNo) {
    if (!dbg_ || subprogram_.empty() || !sym.type) return;
    dbgDeclare(sym.irName, sym.name, sym.isRef ? diRefType(sym.type) : diType(sym.type), loc, argNo);
}

// The instructions get the location of the marker before them; markers go. Instructions before the first
// marker (the parameters' stores) get the function's own line.
std::string IrGen::attachLocations(const std::string& body) {
    std::string out, cur = fnLoc_;
    out.reserve(body.size() + body.size() / 4);
    size_t pos = 0;
    while (pos < body.size()) {
        size_t nl = body.find('\n', pos);
        if (nl == std::string::npos) nl = body.size();
        std::string line = body.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.compare(0, 8, "  ;@dbg ") == 0) {
            cur = line.substr(8);
            continue;
        }
        if (line.size() > 2 && line[0] == ' ' && line[1] == ' ' && line[2] != ';' &&
            line.find("!dbg") == std::string::npos) {
            size_t comment = line.find(" ;");
            if (comment == std::string::npos) line += ", !dbg " + cur;
            else line.insert(comment, ", !dbg " + cur);
        }
        out += line;
        out += '\n';
    }
    return out;
}

// The compile unit, the module flags that ask for CodeView, and every metadata node.
void IrGen::emitDebugMetadata() {
    std::string globals;
    for (auto& g : diGlobals_) globals += (globals.empty() ? "" : ", ") + g;
    out_ << "\ndeclare void @llvm.dbg.declare(metadata, metadata, metadata)\n\n";
    out_ << "!llvm.dbg.cu = !{" << cu_ << "}\n";
    std::string f1 = meta("!{i32 2, !\"CodeView\", i32 1}"), f2 = meta("!{i32 2, !\"Debug Info Version\", i32 3}");
    out_ << "!llvm.module.flags = !{" << f1 << ", " << f2 << "}\n";
    out_ << cu_ << " = distinct !DICompileUnit(language: DW_LANG_C99, file: " << diFile(0)
         << ", producer: \"vizcomp\", isOptimized: " << (optimized_ ? "true" : "false")
         << ", runtimeVersion: 0, emissionKind: FullDebug, globals: !{" << globals << "})\n";
    out_ << meta_.str();
}

// A global variable's debug info: returns ", !dbg !N" to put after its definition.
std::string IrGen::dbgGlobal(const GlobalVarDecl& g) {
    if (!dbg_) return "";
    std::string type = g.sym.isRef ? diRefType(g.type.type) : diType(g.type.type);
    std::string var = meta("distinct !DIGlobalVariable(name: " + diQuote(g.name) + ", scope: " + cu_ + ", file: " +
                           diFile(g.loc.file) + ", line: " + std::to_string(g.loc.line) + ", type: " + type +
                           ", isLocal: false, isDefinition: true)");
    std::string expr = meta("!DIGlobalVariableExpression(var: " + var + ", expr: !DIExpression())");
    diGlobals_.push_back(expr);
    return ", !dbg " + expr;
}

} // namespace viz
