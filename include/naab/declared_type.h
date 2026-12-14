#pragma once
// What a declared type admits -- one rule for both engines (A310).
//
// The tree-walker has checked declared types since `dbe4a5f5` (parameters on
// every call path, return values, `let x: T`, struct literal fields). The VM,
// added four days later, never did: its function record had a slot for the
// parameter types that the compiler never filled, so on the default engine
// -- the only one allowed under enforce -- `fn f(x: int)` took a string and
// `fn g() -> int` returned one. The tree-walker's helpers moved here, and both
// engines call them, so the rule and its messages cannot drift apart.
//
// Two value representations meet here:
//   - a struct instance is a StructValue on the tree-walker and, on the VM, a
//     dict that carries "__struct_name__";
//   - an enum value is TAG_ENUM on both engines (isInt() admits it too);
//   - a function value is a FunctionValue on the tree-walker and a VMClosure
//     on the VM, which getTypeName() calls "unknown".
// A generic type parameter (`T`) admits anything where nothing has filled it
// in: the tree-walker substitutes it on a direct call, but on a callback, a
// return or a struct field it used to read "expects unknown" and refuse every
// value.
#include "naab/ast.h"
#include "naab/interpreter.h"
#include "naab/naab_val.h"

#include <string>

namespace naab {
namespace types {

using interpreter::NaabVal;

// The struct a value is an instance of, on either engine; false for a value
// that is not a struct instance.
inline bool structNameOf(const NaabVal& v, std::string& out) {
    if (v.isStructVal()) {
        const auto& sv = v.asStructConst();
        if (!sv) return false;
        out = sv->type_name;
        return true;
    }
    if (v.isDict()) {
        const auto& d = v.asDictConst();
        auto it = d.find("__struct_name__");
        if (it != d.end() && it->second.isString()) {
            out = it->second.asString();
            return true;
        }
    }
    return false;
}

// The name a message shows for a value's type.
inline std::string valueTypeName(const NaabVal& v) {
    std::string name;
    if (structNameOf(v, name)) return "struct";
    if (v.isVMClosure()) return "function";   // the VM's own function value
    return v.getTypeName();
}

inline bool valueMatchesType(const NaabVal& v, const ast::Type& type) {
    if (type.is_nullable && v.isNull()) return true;
    switch (type.kind) {
        case ast::TypeKind::Union:
            for (const auto& member : type.union_types) {
                if (valueMatchesType(v, member)) return true;
            }
            return false;
        case ast::TypeKind::Int:    return v.isInt();
        case ast::TypeKind::Float:  return v.isDouble();
        case ast::TypeKind::String: return v.isString();
        case ast::TypeKind::Bool:   return v.isBool();
        case ast::TypeKind::Void:   return v.isNull();
        case ast::TypeKind::List:   return v.isList();
        case ast::TypeKind::Dict: {
            std::string unused;
            return v.isDict() && !structNameOf(v, unused);
        }
        case ast::TypeKind::Struct: {
            std::string actual;
            if (!structNameOf(v, actual)) return false;
            const std::string& expected = type.struct_name;
            if (actual == expected) return true;
            // A specialization of a generic struct (Box_int is a Box).
            const std::string prefix = expected + "_";
            return actual.size() >= prefix.size() &&
                   actual.compare(0, prefix.size(), prefix) == 0;
        }
        // A function is the tree-walker's FunctionValue or the VM's closure.
        case ast::TypeKind::Function: return v.isFunction() || v.isVMClosure();
        case ast::TypeKind::Enum:     return v.isInt() || v.isEnum();
        case ast::TypeKind::Any:      return true;
        case ast::TypeKind::TypeParameter: return true;
        case ast::TypeKind::Block:    return false;
    }
    return false;
}

inline std::string formatTypeName(const ast::Type& type) {
    std::string base;
    switch (type.kind) {
        case ast::TypeKind::Int:      base = "int"; break;
        case ast::TypeKind::Float:    base = "float"; break;
        case ast::TypeKind::String:   base = "string"; break;
        case ast::TypeKind::Bool:     base = "bool"; break;
        case ast::TypeKind::Void:     base = "null"; break;
        case ast::TypeKind::List:     base = "array"; break;
        case ast::TypeKind::Dict:     base = "dict"; break;
        case ast::TypeKind::Any:      base = "any"; break;
        case ast::TypeKind::Function: base = "function"; break;
        case ast::TypeKind::Struct:   base = type.struct_name; break;
        case ast::TypeKind::Enum:     base = type.enum_name; break;
        case ast::TypeKind::TypeParameter:
            base = type.type_parameter_name.empty() ? "unknown" : type.type_parameter_name;
            break;
        case ast::TypeKind::Union:
            for (size_t i = 0; i < type.union_types.size(); i++) {
                if (i > 0) base += " | ";
                base += formatTypeName(type.union_types[i]);
            }
            break;
        case ast::TypeKind::Block:    base = "unknown"; break;
    }
    if (type.is_nullable) base += "?";
    return base;
}

// Each returns "" when the value is admitted, else the error the program sees
// (catchable: a type error is a runtime error, not a governance refusal).

inline std::string paramTypeError(const NaabVal& v, const ast::Type& type,
                                  const std::string& param, const std::string& fn) {
    if (type.kind == ast::TypeKind::TypeParameter) return "";
    if (!type.is_nullable && v.isNull()) {
        return "Null safety error: Cannot pass null to non-nullable parameter '" +
               param + "' of function '" + fn + "'" +
               "\n  Expected: " + formatTypeName(type) +
               "\n  Got: null" +
               "\n  Help: Change parameter to nullable: " + formatTypeName(type) + "?";
    }
    if (type.kind == ast::TypeKind::Any || valueMatchesType(v, type)) return "";
    return "Type error: Parameter '" + param + "' of function '" + fn +
           "' expects " + formatTypeName(type) + ", but got " + valueTypeName(v);
}

inline std::string returnTypeError(const NaabVal& v, const ast::Type& type,
                                   const std::string& fn) {
    if (type.kind == ast::TypeKind::TypeParameter) return "";
    if (!type.is_nullable && type.kind != ast::TypeKind::Void && v.isNull()) {
        return "Null safety error: Cannot return null from function '" + fn +
               "' with non-nullable return type " + formatTypeName(type) +
               "\n  Help: Change return type to nullable: " + formatTypeName(type) + "?";
    }
    if (type.kind == ast::TypeKind::Any || type.kind == ast::TypeKind::Void) return "";
    if (valueMatchesType(v, type)) return "";
    return "Type error: Function '" + fn + "' expects return type " +
           formatTypeName(type) + ", but got " + valueTypeName(v);
}

inline std::string variableTypeError(const NaabVal& v, const ast::Type& type,
                                     const std::string& name) {
    if (!type.is_nullable && v.isNull() && type.kind != ast::TypeKind::TypeParameter) {
        return "Null safety error: Cannot assign null to non-nullable variable '" +
               name + "' of type " + formatTypeName(type) +
               "\n  Help: Change to nullable type if null values are expected: " +
               formatTypeName(type) + "?";
    }
    if (valueMatchesType(v, type)) return "";
    return "Type error: Variable '" + name + "' expects " + formatTypeName(type) +
           ", but got " + valueTypeName(v);
}

inline std::string fieldTypeError(const NaabVal& v, const ast::Type& type,
                                  const std::string& field, const std::string& struct_name) {
    if (type.kind == ast::TypeKind::Any || valueMatchesType(v, type)) return "";
    return "Type error: Field '" + field + "' of struct '" + struct_name +
           "' expects " + formatTypeName(type) + ", but got " + valueTypeName(v);
}

}  // namespace types
}  // namespace naab
