#include "GMProtocol.h"

#include <nlohmann/json.hpp>

namespace GM
{
    namespace Protocol
    {
        namespace
        {
            using Json = nlohmann::json;

            Value JsonToValue(const Json& node)
            {
                if (node.is_null())
                    return Value();
                if (node.is_boolean())
                    return Value(node.get<bool>());
                if (node.is_number_integer())
                    return Value(node.get<int64_t>());
                if (node.is_number())
                    return Value(node.get<double>());
                if (node.is_string())
                    return Value(node.get<std::string>());
                if (node.is_array())
                {
                    Value::Array items;
                    items.reserve(node.size());
                    for (const auto& item : node)
                        items.push_back(JsonToValue(item));
                    return Value::MakeArray(std::move(items));
                }
                if (node.is_object())
                {
                    Value::Object fields;
                    for (auto it = node.begin(); it != node.end(); ++it)
                        fields.emplace(it.key(), JsonToValue(it.value()));
                    return Value::MakeObject(std::move(fields));
                }
                return Value();
            }

            Json ValueToJson(const Value& value)
            {
                switch (value.GetKind())
                {
                case Value::Kind::Null:
                    return nullptr;
                case Value::Kind::Bool:
                    return value.AsBool();
                case Value::Kind::Int:
                    return value.AsInt();
                case Value::Kind::Number:
                    return value.AsDouble();
                case Value::Kind::String:
                    return value.AsString();
                case Value::Kind::Array:
                {
                    Json items = Json::array();
                    for (const auto& item : value.AsArray())
                        items.push_back(ValueToJson(item));
                    return items;
                }
                case Value::Kind::Object:
                {
                    Json object = Json::object();
                    for (const auto& field : value.AsObject())
                        object[field.first] = ValueToJson(field.second);
                    return object;
                }
                default:
                    return nullptr;
                }
            }
        }

        bool DecodeRequest(const std::string& jsonText, std::string& command, Value& args, std::string& error)
        {
            try
            {
                const Json message = Json::parse(jsonText);
                command = message.at("command").get<std::string>();
                args = JsonToValue(message.at("args"));
                return true;
            }
            catch (const std::exception& ex)
            {
                error = ex.what();
                return false;
            }
        }

        std::string EncodeResponse(bool ok, const Value& payload)
        {
            Json envelope = ok
                ? Json{ {"ok", true}, {"result", ValueToJson(payload)} }
                : Json{ {"ok", false}, {"error", ValueToJson(payload)} };
            return envelope.dump(-1, ' ', false, Json::error_handler_t::replace);
        }
    }
}
