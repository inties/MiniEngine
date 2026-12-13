#include "pch.h"
#include "GM.h"

#include <cmath>
#include <map>

namespace
{
    struct Command
    {
        GM::Json description;
        std::vector<GM::Parameter> parameters;
        GM::Handler handler;
    };

    std::map<std::string, Command> s_Commands;

    bool MatchesType(const GM::Json& value, const std::string& type)
    {
        if (type != "float3")
            return value.is_string();

        if (!value.is_array() || value.size() != 3)
            return false;
        for (const auto& component : value)
            if (!component.is_number() || !std::isfinite(component.get<float>()))
                return false;
        return true;
    }
}

GM::Json GM::Success(Json result)
{
    return {{"ok", true}, {"result", std::move(result)}};
}

GM::Json GM::Error(std::string message)
{
    return {{"ok", false}, {"error", std::move(message)}};
}

void GM::Register(std::string name, std::string description, std::vector<Parameter> parameters, Handler handler)
{
    Json args = Json::array();
    for (const auto& parameter : parameters)
        args.push_back({{"name", parameter.name}, {"type", parameter.type}, {"description", parameter.description},
            {"required", parameter.required}, {"positional", parameter.positional}});
    Json metadata = {{"name", name}, {"description", std::move(description)}, {"parameters", std::move(args)}};
    s_Commands.emplace(std::move(name), Command{std::move(metadata), std::move(parameters), std::move(handler)});
}

void GM::Execute(const std::string& request, Reply reply)
{
    if (s_Commands.find("help") == s_Commands.end())
    {
        Register("help", u8"查询可用命令或参数。", {{"command", "string", u8"要查询的命令名。", false, true}},
            [](const Json& args, Reply respond)
            {
                if (args.contains("command"))
                {
                    const auto command = s_Commands.find(args.at("command").get<std::string>());
                    respond(command == s_Commands.end() ? Error(u8"未知命令。" + args.at("command").get<std::string>()) :
                        Success(command->second.description));
                    return;
                }

                Json descriptions = Json::array();
                for (const auto& command : s_Commands)
                    descriptions.push_back(command.second.description);
                respond(Success(std::move(descriptions)));
            });
    }

    try
    {
        const Json message = Json::parse(request);
        const std::string name = message.at("command").get<std::string>();
        const Json& args = message.at("args");
        const auto command = s_Commands.find(name);
        if (command == s_Commands.end())
        {
            reply(Error(u8"未知命令。" + name));
            return;
        }
        if (!args.is_object())
        {
            reply(Error(u8"命令参数必须是 JSON 对象。"));
            return;
        }

        size_t matched = 0;
        for (const auto& parameter : command->second.parameters)
        {
            const auto value = args.find(parameter.name);
            if (value == args.end() && !parameter.required)
                continue;
            if (value == args.end() || !MatchesType(*value, parameter.type))
            {
                reply(Error(u8"缺少参数或参数类型错误。" + parameter.name));
                return;
            }
            ++matched;
        }
        if (matched != args.size())
        {
            reply(Error(u8"包含未知参数。"));
            return;
        }
        command->second.handler(args, reply);
    }
    catch (const std::exception& error)
    {
        reply(Error(error.what()));
    }
}

