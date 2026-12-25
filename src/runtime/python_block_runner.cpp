#include "naab/python_block_runner.h"
#include "naab/interpreter.h"   // PythonObjectValue
#include <nlohmann/json.hpp>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace naab {
namespace runtime {

const char* const kPolyglotValueTooDeep =
    "Polyglot marshalling error: nested structure exceeds maximum depth (64)\n\n"
    "  Help:\n"
    "  - A self-referential structure (a list or dict containing itself) has no\n"
    "    finite depth and cannot cross the language boundary.\n"
    "  - Flatten or break the cycle before returning the value.\n\n"
    "  Example:\n"
    "    x Wrong: a = []; a.append(a); a\n"
    "    v Right: a = []; a.append(1); a\n";

// The block is parsed before anything runs and split at its last expression,
// so each statement runs once. A failure is reported by Python itself, without
// the runner's own frame. In the JSON, a dict is {"d": ...} so that the other
// three cases can be told from one: {"f": text} a float JSON has no number
// for, {"o": text} an object NAAb shows as text, {"e": text} a refusal.
const char* const kPythonBlockRunner = R"PY(
def _naab_run(g):
    import ast, sys
    path, marker = sys.argv[1:3]
    sys.argv[:] = [path]
    g["__file__"] = path
    # As inside NAAb: UTF-8, and a line ends in \n, whatever the system's own.
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    del g["_naab_run"]

    def fail(error, tb):
        error.__traceback__ = tb
        sys.excepthook(type(error), error, tb)
        sys.exit(1)

    with open(path, encoding="utf-8") as f:
        text = f.read()
    try:
        tree = ast.parse(text, path)
    except (SyntaxError, ValueError) as error:
        fail(error, None)
    last = None
    if tree.body and isinstance(tree.body[-1], ast.Expr):
        last = ast.Expression(tree.body.pop().value)
    value = None
    try:
        exec(compile(tree, path, "exec", dont_inherit=True), g)
        if last is not None:
            value = eval(compile(last, path, "eval", dont_inherit=True), g)
    except Exception as error:
        fail(error, error.__traceback__.tb_next)

    class Refused(Exception):
        pass

    def utf8(s):
        try:
            s.encode("utf-8")
            return True
        except UnicodeEncodeError:
            return False

    def encode(o, depth):
        if depth > 64:
            raise Refused("depth")
        if o is None or o is True or o is False:
            return o
        if isinstance(o, int):
            o = int(o)
            return o if abs(o) < 2 ** 63 else encode(float(o), depth)
        if isinstance(o, float):
            o = float(o)
            return o if abs(o) <= sys.float_info.max else {"f": repr(o)}
        if isinstance(o, str):
            return str(o) if utf8(o) else ""
        if isinstance(o, (list, tuple)):
            return [encode(x, depth + 1) for x in o]
        if isinstance(o, dict):
            out = {}
            for k, v in o.items():
                if not isinstance(k, str):
                    raise Refused("Dictionary keys must be strings")
                if not utf8(k):
                    raise Refused("Failed to convert dictionary key to string")
                out[k] = encode(v, depth + 1)
            return {"d": out}
        try:
            shown = str(o)
        except Exception:
            shown = "<python-object>"
        return {"o": shown if utf8(shown) else "<python-object>"}

    try:
        result = encode(value, 0)
    except (Refused, OverflowError) as error:
        result = {"e": str(error)}
    import json
    try:
        sys.stdout.flush()
    except Exception:
        pass
    out = sys.__stdout__
    out.flush()
    out.buffer.write(("\n" + marker + json.dumps(result) + "\n").encode("ascii"))
    out.flush()


if __name__ == "__main__":
    _naab_run(globals())
)PY";

namespace {

// Ordered: a dict is filled in the order Python had it, as inside NAAb. The
// order it is later shown in depends on that.
using Json = nlohmann::ordered_json;

interpreter::NaabVal fromJson(const Json& j) {
    using interpreter::NaabVal;
    if (j.is_null()) return NaabVal::makeNull();
    if (j.is_boolean()) return NaabVal::makeBool(j.get<bool>());
    if (j.is_number_integer()) {
        const auto v = j.get<std::int64_t>();
        if (v >= INT32_MIN && v <= INT32_MAX) return NaabVal::makeInt(static_cast<int>(v));
        return NaabVal::makeDouble(static_cast<double>(v));
    }
    if (j.is_number()) return NaabVal::makeDouble(j.get<double>());
    if (j.is_string()) return NaabVal::makeString(j.get<std::string>());
    if (j.is_array()) {
        std::vector<NaabVal> list;
        list.reserve(j.size());
        for (const auto& item : j) list.push_back(fromJson(item));
        return NaabVal::makeList(std::move(list));
    }
    const auto& [kind, body] = *j.items().begin();
    if (kind == "d") {
        std::unordered_map<std::string, NaabVal> dict;
        for (const auto& [key, item] : body.items()) dict[key] = fromJson(item);
        return NaabVal::makeDict(std::move(dict));
    }
    const auto text = body.get<std::string>();
    if (kind == "f") {
        constexpr double inf = std::numeric_limits<double>::infinity();
        return NaabVal::makeDouble(text == "inf" ? inf : text == "-inf" ? -inf
                                       : std::numeric_limits<double>::quiet_NaN());
    }
    if (kind == "o") {
        auto shown = std::make_shared<interpreter::PythonObjectValue>();
        shown->repr = text;
        return NaabVal::makePythonObject(std::move(shown));
    }
    throw std::runtime_error("Python execution error: " +
                             (text == "depth" ? std::string(kPolyglotValueTooDeep) : text));
}

}  // namespace

interpreter::NaabVal takePythonBlockValue(std::string& output, const std::string& marker) {
    const std::string before = "\n" + marker;
    const size_t at = output.rfind(before);
    if (at == std::string::npos) return interpreter::NaabVal::makeNull();
    const size_t begin = at + before.size();
    const size_t end = output.find('\n', begin);
    const std::string line = output.substr(begin, end == std::string::npos ? end : end - begin);
    // What follows the line came from something the block left running.
    output.erase(at, end == std::string::npos ? end : end + 1 - at);
    Json j;
    try {
        j = Json::parse(line);
    } catch (const Json::exception&) {
        throw std::runtime_error("Python execution error: the block's value did not arrive whole");
    }
    return fromJson(j);
}

} // namespace runtime
} // namespace naab
