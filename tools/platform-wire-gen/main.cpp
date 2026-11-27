/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <EntropyReflect/Annotations.h>
#include <EntropyReflect/CodeText.h>
#include <EntropyReflect/Generator.h>
#include <EntropyReflect/IGeneratorModule.h>
#include <Networking/Protocol/FieldOrdinals.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/SHA256.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <llvm/Support/ConvertUTF.h>
#endif

namespace {
using namespace Volary::Core::Bind;
using Volary::Core::Reflect::Generator;

constexpr std::string_view RECORD = "volary::wire.record";
constexpr std::string_view ENUM = "volary::wire.enum";
constexpr std::string_view FIELD = "volary::wire.field";
constexpr std::string_view OPERATIONS = "volary::wire.operations";

std::string_view text(const Json& node, std::string_view key) {
    const auto found = node.find(key);
    if (found == node.end() || !found->is_string()) {
        return {};
    }
    return found->get_ref<const std::string&>();
}

bool wireName(std::string_view name, bool upper) {
    if (!CodeText::isCIdentifier(name) || name.find('_') != name.npos) {
        return false;
    }
    if (upper) {
        return CodeText::isUpperCase(name.front());
    }
    return CodeText::isLowerCase(name.front()) && name != "union" && name != "group";
}

uint64_t operationId(std::string_view name) {
    constexpr std::string_view app = "org.volary.core.protocol";
    llvm::SHA256 sha;
    sha.update(std::format("volary.app-contract.v1:operation:{}:{}{}", app.size(), app, name));
    const auto digest = sha.final();
    uint64_t id = 0;
    for (size_t index = 0; index < sizeof(id); ++index) {
        id = (id << 8) | digest[index];
    }
    return id | (uint64_t{1} << 63);
}

std::string upperName(std::string_view name) {
    std::string result;
    for (size_t index = 0; index < name.size(); ++index) {
        const auto character = static_cast<unsigned char>(name[index]);
        if (index != 0 && std::isupper(character) && std::islower(static_cast<unsigned char>(name[index - 1]))) {
            result += '_';
        }
        result += static_cast<char>(std::toupper(character));
    }
    return result;
}

struct Field {
    unsigned ordinal;
    std::string name;
    std::string type;
    std::string defaultValue;
    std::string group;
};

class PlatformWireGenerator final : public IGeneratorModule {
public:
    std::string_view name() const noexcept override {
        return "PlatformWire";
    }

    std::string_view parentName() const noexcept override {
        return "Reflect";
    }

    void registerAnnotations(Annotations& annotations) const override {
        constexpr auto INTEGER = Annotations::ArgumentKind::Integer;
        constexpr auto STRING = Annotations::ArgumentKind::String;
        constexpr auto BOOLEAN = Annotations::ArgumentKind::Boolean;
        for (const auto& [name, target, tag, arguments] : {
                 std::tuple{RECORD, "record", "Record", std::vector<Annotations::ArgumentKind>{}},
                 std::tuple{ENUM, "enum", "Enum", std::vector<Annotations::ArgumentKind>{}},
                 std::tuple{OPERATIONS, "record", "Operations", std::vector<Annotations::ArgumentKind>{}},
                 std::tuple{FIELD, "field", "Field", std::vector{INTEGER, STRING, STRING, STRING, BOOLEAN}}}) {
            Annotations::Definition definition{std::string(name), std::string(name),
                                               std::format("Volary::PlatformWire::Tag::{}", tag), {target}, arguments, {}};
            definition.optionalTag = true;
            annotations.addDefinition(std::move(definition));
        }
    }

    std::vector<OutputFile> emit(const ModuleRun& run, const Json&) const override {
        const auto* description = run.completed<Description>("Reflect");
        if (description == nullptr) {
            return {};
        }
        std::vector<DeclarationView> records;
        std::vector<DeclarationView> enumerations;
        std::vector<DeclarationView> operations;
        description->visitDeclarations([&](const Json& value) {
            DeclarationView declaration(*description, &value);
            if (declaration.annotation(*run.annotations, RECORD)) {
                records.push_back(declaration);
            }
            if (declaration.annotation(*run.annotations, ENUM)) {
                enumerations.push_back(declaration);
            }
            if (declaration.annotation(*run.annotations, OPERATIONS)) {
                operations.push_back(declaration);
            }
        });
        if (operations.empty()) {
            run.report->error(nullptr, "Expected platform operations records");
            return {};
        }

        std::map<std::string, std::string> types;
        std::set<std::string> names{"PlatformFrame", "PlatformFrameHeader"};
        for (const auto declaration : records) {
            if (!addType(run, declaration, "record", types, names)) {
                return {};
            }
        }
        for (const auto declaration : enumerations) {
            if (!addType(run, declaration, "enum", types, names)) {
                return {};
            }
        }

        std::string schema = "@0xb699fe499e46d8df;\nusing Cxx = import \"/capnp/c++.capnp\";\n"
                             "$Cxx.namespace(\"EntropyEngine::Networking::Protocol\");\n\n"
                             "struct PlatformFrame {\n  header @0 :PlatformFrameHeader;\n  body @1 :AnyPointer;\n}\n\n"
                             "struct PlatformFrameHeader {\n  magic @0 :UInt64;\n  version @1 :UInt32;\n  operationId @2 :UInt64;\n}\n\n";
        for (const auto enumeration : enumerations) {
            if (!emitEnum(run, enumeration, schema)) {
                return {};
            }
        }
        for (const auto record : records) {
            std::vector<Field> fields;
            if (!readFields(run, *description, record, types, fields, false)) {
                return {};
            }
            schema += std::format("struct {} {{\n", record.name());
            std::set<std::string> groups;
            for (const auto& field : fields) {
                if (field.group.empty()) {
                    emitField(schema, field, "  ");
                } else if (groups.insert(field.group).second) {
                    if (field.group == "*") {
                        schema += "  union {\n";
                    } else {
                        schema += std::format("  {} :union {{\n", field.group);
                    }
                    for (const auto& member : fields) {
                        if (member.group == field.group) {
                            emitField(schema, member, "    ");
                        }
                    }
                    schema += "  }\n";
                }
            }
            schema += "}\n\n";
        }

        std::string output;
        std::set<uint64_t> ids;
        std::set<std::string> upperNames;
        for (const auto record : operations) {
            if (record.kind() != "record" || Description::namespacePath(record.json()) != "Volary::PlatformWire") {
                run.report->error(record.json().value("location", Json()), "Invalid platform operations record");
                return {};
            }
            std::vector<Field> fields;
            if (!readFields(run, *description, record, types, fields, true)) {
                return {};
            }
            for (const auto& field : fields) {
                const auto id = operationId(field.name);
                std::string title = field.name;
                title.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(title.front())));
                const auto upper = upperName(field.name);
                if (!ids.insert(id).second || !upperNames.insert(upper).second) {
                    run.report->error(nullptr, "Duplicate platform operation ID or generated name");
                    return {};
                }
                output += std::format("VOLARY_PLATFORM_OPERATION({}, {}, {}, {}, 0x{:016x}ULL)\n", field.name, title, upper, field.type, id);
            }
        }
        if (records.empty() || output.empty()) {
            run.report->error(nullptr, "Platform wire declarations or operations are empty");
            return {};
        }
        return {{"PlatformTypes.capnp", std::move(schema)}, {"PlatformOperations.inc", std::move(output)}};
    }

private:
    static bool addType(const ModuleRun& run, DeclarationView declaration, std::string_view kind,
                        std::map<std::string, std::string>& types, std::set<std::string>& names) {
        const auto location = declaration.json().value("location", Json());
        if (declaration.kind() != kind || Description::namespacePath(declaration.json()) != "Volary::PlatformWire" ||
            !declaration.json().value("complete", false) ||
            !wireName(declaration.name(), true) || !names.emplace(declaration.name()).second ||
            !types.emplace(declaration.id(), declaration.name()).second) {
            run.report->error(location, "Invalid or duplicate platform wire type");
            return false;
        }
        return true;
    }

    static std::optional<std::string> wireType(const Description& description, TypeView type,
                                                const std::map<std::string, std::string>& types) {
        if (type.isConst() || type.json().value("effective_volatile", false) || type.json().value("effective_restrict", false)) {
            return std::nullopt;
        }
        for (const Json* node = &type.json(); node != nullptr; node = Description::objectSugarStep(*node)) {
            auto alias = text(*node, "qualified");
            if (alias.starts_with("::")) {
                alias.remove_prefix(2);
            }
            if (alias.starts_with("std::")) {
                alias.remove_prefix(5);
            }
            constexpr std::pair<std::string_view, std::string_view> aliases[] = {
                {"int8_t", "Int8"}, {"uint8_t", "UInt8"}, {"int16_t", "Int16"}, {"uint16_t", "UInt16"},
                {"int32_t", "Int32"}, {"uint32_t", "UInt32"}, {"int64_t", "Int64"}, {"uint64_t", "UInt64"}
            };
            for (const auto& [name, wire] : aliases) {
                if (alias == name) {
                    return std::string(wire);
                }
            }
        }
        const auto semantic = type.semantic();
        if (semantic.kind() == "builtin") {
            const auto name = text(semantic.json(), "name");
            if (name == "bool") {
                return "Bool";
            }
            if (name == "float") {
                return "Float32";
            }
            if (name == "double") {
                return "Float64";
            }
            return std::nullopt;
        }
        const auto declaration = semantic.declaration();
        if (!declaration || Description::namespacePath(declaration.json()) != "Volary::PlatformWire") {
            return std::nullopt;
        }
        if (declaration.name() == "Text" || declaration.name() == "Data" || declaration.name() == "Void") {
            return std::string(declaration.name());
        }
        if (declaration.name() == "List") {
            const auto& args = semantic.json().at("args");
            if (!args.is_array() || args.size() != 1 || text(args[0], "kind") != "type") {
                return std::nullopt;
            }
            auto element = wireType(description, TypeView(description, &args[0].at("type")), types);
            if (!element || *element == "Void") {
                return std::nullopt;
            }
            return std::format("List({})", *element);
        }
        const auto found = types.find(std::string(declaration.id()));
        if (found == types.end()) {
            return std::nullopt;
        }
        return found->second;
    }

    static bool readFields(const ModuleRun& run, const Description& description, DeclarationView declaration,
                           const std::map<std::string, std::string>& types, std::vector<Field>& result, bool operations) {
        std::set<std::string> names;
        std::map<std::string, size_t> groups;
        std::vector<std::optional<unsigned>> ordinals;
        if (!declaration.json().value("complete", false) || !declaration.json().at("bases").empty()) {
            run.report->error(declaration.json().value("location", Json()), "Platform wire record must be complete and have no bases");
            return false;
        }
        for (const auto field : declaration.fields()) {
            const auto location = field.json().value("location", Json());
            const auto* annotation = field.annotation(*run.annotations, FIELD);
            const auto* provenance = run.annotations->provenance(field.id(), FIELD);
            if (annotation == nullptr || provenance == nullptr || provenance->size() != 1 ||
                field.json().value("static", false) || !field.json().at("bit_width").is_null()) {
                run.report->error(location, "Platform wire field requires exactly one annotation");
                return false;
            }

            std::optional<unsigned> ordinal;
            if ((*annotation)[4].at("value").get<bool>()) {
                const auto ordinalText = text((*annotation)[0], "value");
                unsigned number = 0;
                const auto parsed = std::from_chars(ordinalText.data(), ordinalText.data() + ordinalText.size(), number);
                if (parsed.ec != std::errc{} || parsed.ptr != ordinalText.data() + ordinalText.size() || number > 65535) {
                    run.report->error(location, "Invalid platform wire ordinal");
                    return false;
                }

                ordinal = number;
            }

            const std::string name(text((*annotation)[1], "value"));
            const std::string defaultValue(text((*annotation)[2], "value"));
            const std::string group(text((*annotation)[3], "value"));
            auto type = wireType(description, field.type(), types);
            if (!wireName(name, false) || !names.insert(name).second || !type ||
                (!group.empty() && group != "*" && !wireName(group, false)) ||
                (operations && (!group.empty() || !defaultValue.empty() || field.type().semantic().kind() != "record" ||
                                !types.contains(std::string(field.type().semantic().id()))))) {
                run.report->error(location, "Invalid platform wire field");
                return false;
            }
            if (!defaultValue.empty() && !validDefault(defaultValue, *type, field.type().semantic())) {
                run.report->error(location, "Invalid platform wire default");
                return false;
            }
            if (!group.empty()) {
                ++groups[group];
            }

            ordinals.push_back(ordinal);
            result.push_back({0, name, *type, defaultValue, group});
        }
        for (const auto& [group, count] : groups) {
            if (count < 2 || (group != "*" && names.contains(group))) {
                run.report->error(declaration.json().value("location", Json()), "Invalid platform wire union group");
                return false;
            }
        }
        const auto ordinalError = Volary::Networking::assignFieldOrdinals(ordinals);
        if (!ordinalError.empty()) {
            run.report->error(declaration.json().value("location", Json()),
                              std::format("Platform wire ordinal assignment failed ({})", ordinalError));
            return false;
        }

        for (size_t index = 0; index < result.size(); ++index) {
            result[index].ordinal = *ordinals[index];
        }

        std::ranges::sort(result, {}, &Field::ordinal);
        return true;
    }

    static bool validDefault(std::string_view value, std::string_view type, TypeView semantic) {
        if (type == "Bool") {
            return value == "true" || value == "false";
        }
        if (type == "Float32" || type == "Float64") {
            double number = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
            return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
        }
        if (type.starts_with("UInt")) {
            uint64_t number = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
                return false;
            }
            if (type == "UInt8") {
                return number <= UINT8_MAX;
            }
            if (type == "UInt16") {
                return number <= UINT16_MAX;
            }
            if (type == "UInt32") {
                return number <= UINT32_MAX;
            }
            return type == "UInt64";
        }
        if (type.starts_with("Int")) {
            int64_t number = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
                return false;
            }
            if (type == "Int8") {
                return number >= INT8_MIN && number <= INT8_MAX;
            }
            if (type == "Int16") {
                return number >= INT16_MIN && number <= INT16_MAX;
            }
            if (type == "Int32") {
                return number >= INT32_MIN && number <= INT32_MAX;
            }
            return type == "Int64";
        }
        if (semantic.kind() == "enum") {
            for (const auto enumerator : semantic.declaration().enumerators()) {
                auto name = enumerator.name();
                if (name.ends_with('_')) {
                    name.remove_suffix(1);
                }
                if (value == name) {
                    return true;
                }
            }
        }
        return false;
    }

    static void emitField(std::string& schema, const Field& field, std::string_view indent) {
        schema += std::format("{}{} @{} :{}", indent, field.name, field.ordinal, field.type);
        if (!field.defaultValue.empty()) {
            schema += std::format(" = {}", field.defaultValue);
        }
        schema += ";\n";
    }

    static bool emitEnum(const ModuleRun& run, DeclarationView declaration, std::string& schema) {
        std::map<unsigned, std::string> values;
        std::set<std::string> names;
        for (const auto enumerator : declaration.enumerators()) {
            std::string name(enumerator.name());
            if (name.ends_with('_')) {
                name.pop_back();
            }
            const Json& value = enumerator.json().at("value").at("value");
            const auto number = text(value, "value");
            unsigned ordinal = 0;
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), ordinal);
            if (!wireName(name, false) || !names.insert(name).second || number.empty() || parsed.ec != std::errc{} ||
                parsed.ptr != number.data() + number.size() || ordinal > 65535 || !values.emplace(ordinal, name).second) {
                run.report->error(enumerator.json().value("location", Json()), "Invalid platform enum value");
                return false;
            }
        }
        schema += std::format("enum {} {{\n", declaration.name());
        unsigned expected = 0;
        for (const auto& [ordinal, name] : values) {
            if (ordinal != expected++) {
                run.report->error(declaration.json().value("location", Json()), "Platform enum values must be contiguous");
                return false;
            }
            schema += std::format("  {} @{};\n", name, ordinal);
        }
        if (values.empty()) {
            run.report->error(declaration.json().value("location", Json()), "Platform enum is empty");
            return false;
        }
        schema += "}\n\n";
        return true;
    }
};
}

#ifdef _WIN32
int wmain(int argc, wchar_t** wideArguments) {
    std::vector<std::string> arguments(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        if (!llvm::convertWideToUTF8(std::wstring_view(wideArguments[index]), arguments[index])) {
            std::cerr << "Cannot convert command-line arguments to UTF-8.\n";
            return 1;
        }
    }
    std::vector<char*> argumentPointers;
    for (auto& argument : arguments) {
        argumentPointers.push_back(argument.data());
    }
    argumentPointers.push_back(nullptr);
    char** argv = argumentPointers.data();
#else
int main(int argc, char** argv) {
#endif
    Generator::Config config;
    config.name = "platform_wire";
    config.targets = {"PlatformWire"};
    config.modules.push_back([] {
        return std::make_unique<PlatformWireGenerator>();
    });
    return Generator::runCommandLine(argc, argv, std::move(config));
}
